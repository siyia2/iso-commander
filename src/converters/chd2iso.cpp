/* SPDX-License-Identifier: BSD-3-Clause */

#include <cstdio> // Required by the bundled libchdr header (FILE declaration).
#include <chd.h>

import std;
import isocmd.core.cancellation;
import isocmd.ops.convert;
import isocmd.platform.posix;

namespace {
	/// Layout and buffer size parameters for extracting sector user data from CHD hunks.
	struct HunkExtractConfig {
		std::uint32_t hunkSize;       ///< Size of each compressed/decompressed hunk in bytes.
		std::uint32_t rawSectorSize;  ///< Size of each raw sector within a hunk in bytes.
		std::uint32_t sectorsPerHunk; ///< Number of sectors contained in a single hunk.
		std::uint32_t userDataOffset; ///< Byte offset of user payload data inside each raw sector.
	};

	/// Per-worker execution context for parallel hunk decompression and writing.
	struct HunkWorkerContext {
		const std::string& chdPath;            ///< Path to the source CHD file.
		int outputFd;                          ///< Shared descriptor for independent positional writes.
		std::uint32_t startHunk;                    ///< Inclusive starting hunk index for the worker.
		std::uint32_t endHunk;                      ///< Exclusive ending hunk index for the worker.
		HunkExtractConfig config;              ///< Sector layout and hunk extraction configuration.
		std::uint64_t totalUserData;           ///< Exact output size, excluding trailing padding.
		std::atomic<std::size_t>* completedBytes = nullptr; ///< Optional atomic counter of bytes written.
		std::atomic<bool>& errorOccurred;      ///< Shared flag signaling read, open, or cancel failure.
		std::atomic<bool>* cancelled;        ///< Shared cancellation observation.
	};

	/// Conversion parameters describing CHD layout, output hunk count, and exact output size.
	struct HunkConvertParams {
		HunkExtractConfig extract; ///< Sector layout and hunk extraction configuration.
		std::uint32_t totalHunks;       ///< Number of hunks containing output sectors.
		std::uint64_t totalUserData;    ///< Total extracted user data size in bytes.
	};

	/**
	 * @brief Custom deleter for CHD file handles.
	 *
	 * This deleter is designed to be used with std::unique_ptr to automatically
	 * manage the lifetime of CHD file handles. It ensures that chd_close() is
	 * called when the unique_ptr goes out of scope.
	 *
	 * @note This deleter is noexcept and will not throw exceptions during cleanup.
	 */
	struct ChdFileDeleter {
		/**
		 * @brief Closes a CHD file handle.
		 *
		 * @param f Pointer to the CHD file handle to close. If nullptr, the
		 *          function does nothing.
		 */
		void operator()(chd_file* f) const noexcept {

			if (f) chd_close(f);

		}
	};

	/**
	 * @brief RAII smart pointer type for CHD file handles.
	 *
	 * This type alias defines a std::unique_ptr that automatically manages
	 * CHD file handles using ChdFileDeleter. It provides exception-safe
	 * lifetime management for CHD resources.
	 *
	 * Usage example:
	 * @code
	 * chd_file* raw_handle;
	 * if (chd_open("game.chd", CHD_OPEN_READ, NULL, &raw_handle) == CHDERR_SUCCESS) {
	 *     ChdFilePtr handle(raw_handle);
	 *     // Use handle.get() to access the raw pointer
	 *     // Handle will be automatically closed when it goes out of scope
	 * }
	 * @endcode
	 *
	 * @note The underlying CHD file handle can be accessed via .get() method.
	 * @see ChdFileDeleter
	 */
	using ChdFilePtr = std::unique_ptr<chd_file, ChdFileDeleter>;
} // namespace

namespace fs = std::filesystem;

/// Size of the user data payload in a single CD-ROM sector (ISO9660 logical block).
static constexpr std::uint32_t kUserDataSize = 2048;

/** @brief Checks that no additional or incompatible track metadata is present. */
static bool hasSingleChdTrack(chd_file* chd, std::uint32_t tag) {

	const std::uint32_t otherTag = tag == CDROM_TRACK_METADATA2_TAG ?
	    CDROM_TRACK_METADATA_TAG : CDROM_TRACK_METADATA2_TAG;
	const std::pair<std::uint32_t, std::uint32_t> probes[] = {
		{tag, 1}, {otherTag, 0}, {CDROM_OLD_METADATA_TAG, 0},
		{GDROM_TRACK_METADATA_TAG, 0}, {GDROM_OLD_METADATA_TAG, 0},
	};
	char probe[1];
	for (const auto& [probeTag, index] : probes) {
		if (chd_get_metadata(chd, probeTag, index, probe, sizeof(probe), nullptr, nullptr, nullptr) != CHDERR_METADATA_NOT_FOUND)
			return false;
	}
	return true;

}

/** @brief Returns a space-delimited field from CD track metadata. */
static std::string_view chdMetadataField(std::string_view text, std::string_view key) {

	const auto pos = text.find(key);
	if (pos == std::string_view::npos) return {};
	const auto value = text.substr(pos + key.size());
	return value.substr(0, value.find(' '));

}

/** @brief Validates the declared frame count against the aligned logical size. */
static std::uint64_t chdMetadataFrames(std::string_view frameText, std::uint64_t logicalSectors) {

	if (frameText.empty()) return logicalSectors;
	std::uint64_t frames = 0;
	const auto [end, error] = std::from_chars(frameText.data(), frameText.data() + frameText.size(), frames);
	if (error != std::errc{} || end != frameText.data() + frameText.size() ||
	    frames == 0 || frames > logicalSectors || logicalSectors - frames > 3 || logicalSectors % 4 != 0) {
		return logicalSectors;
	}
	return frames;

}

/**
 * @brief Removes CD track-alignment padding for an unambiguous single-track image.
 *
 * CHD CD tracks are rounded up to four frames. Only trust text metadata when
 * exactly one track is present, it has no declared gaps, and its rounded frame
 * count matches the logical sector count. Other layouts keep their logical data.
 */
static std::uint64_t chdTrackSectors(chd_file* chd, std::uint64_t logicalSectors) {

	char metadata[256]{};
	std::uint32_t length = 0;
	std::uint32_t tag = CDROM_TRACK_METADATA2_TAG;
	chd_error status = chd_get_metadata(chd, tag, 0, metadata, sizeof(metadata) - 1,
	                                   &length, nullptr, nullptr);
	if (status == CHDERR_METADATA_NOT_FOUND) {
		tag = CDROM_TRACK_METADATA_TAG;
		status = chd_get_metadata(chd, tag, 0, metadata, sizeof(metadata) - 1,
		                          &length, nullptr, nullptr);
	}
	if (status != CHDERR_NONE || length >= sizeof(metadata)) return logicalSectors;
	if (!hasSingleChdTrack(chd, tag)) return logicalSectors;

	const std::string_view text(metadata);
	if (!text.starts_with("TRACK:1 ")) return logicalSectors;
	if (tag == CDROM_TRACK_METADATA2_TAG &&
	    (chdMetadataField(text, " PREGAP:") != "0" || chdMetadataField(text, " POSTGAP:") != "0")) return logicalSectors;

	return chdMetadataFrames(chdMetadataField(text, " FRAMES:"), logicalSectors);

}

/**
 * @brief Computes the common conversion and progress geometry from the CHD header.
 *
 * Complete sectors must fit within logicalbytes, not merely the allocated hunks.
 * Retain the existing sector-layout detection order for legacy compatibility.
 */
static std::optional<HunkConvertParams> chdConversionParams(chd_file* chd) {

	const chd_header* header = chd_get_header(chd);
	if (!header || header->hunkbytes == 0) return std::nullopt;
	const std::uint32_t hunkSize = header->hunkbytes;
	std::uint32_t rawSectorSize = 0;
	if (hunkSize % 2448 == 0)      rawSectorSize = 2448;
	else if (hunkSize % 2352 == 0) rawSectorSize = 2352;
	else if (hunkSize % 2048 == 0) rawSectorSize = 2048;
	else return std::nullopt;

	const std::uint32_t sectorsPerHunk = hunkSize / rawSectorSize;
	if (header->logicalbytes > static_cast<std::uint64_t>(header->totalhunks) * hunkSize) return std::nullopt;
	const std::uint64_t totalSectors = chdTrackSectors(chd, header->logicalbytes / rawSectorSize);
	if (totalSectors == 0) return std::nullopt;
	const auto totalHunks = static_cast<std::uint32_t>(totalSectors / sectorsPerHunk + (totalSectors % sectorsPerHunk != 0));
	return HunkConvertParams{
		HunkExtractConfig{hunkSize, rawSectorSize, sectorsPerHunk, 0},
		totalHunks,
		totalSectors * kUserDataSize,
	};

}

/** @brief Returns the exact output size used by conversion progress accounting. */
std::size_t estimateChdBytes(const std::string& file) {

	chd_file* rawChd = nullptr;
	if (chd_open(file.c_str(), CHD_OPEN_READ, nullptr, &rawChd) != CHDERR_NONE || !rawChd) return 0;
	ChdFilePtr chd(rawChd);
	const auto params = chdConversionParams(chd.get());
	return params ? params->totalUserData : 0;

}


/**
 * @brief Detects the correct user data offset within a CD-ROM sector layout.
 *
 * Reads logical sector 16 (the ISO9660 Primary Volume Descriptor) and searches
 * for the "CD001" signature to determine the correct user data offset for this
 * specific image layout. Supports both legacy and modern CHD formats.
 *
 * @param chd            Pointer to the opened CHD file.
 * @param hunkSize       Size of each hunk in bytes.
 * @param rawSectorSize  Size of each raw sector (2048, 2352, or 2448 bytes).
 * @param sectorsPerHunk Number of sectors contained within a single hunk.
 *
 * @return The detected user data offset in bytes (0, 16, or 24), or a sensible fallback offset if detection fails.
 */
static std::uint32_t detectUserDataOffset(chd_file* chd, std::uint32_t hunkSize, std::uint32_t rawSectorSize, std::uint32_t sectorsPerHunk) {

	if (rawSectorSize == 2048) return 0;

	std::uint32_t targetHunk = 16 / sectorsPerHunk;
	std::uint32_t sectorIndex = 16 % sectorsPerHunk;
	std::vector<std::uint8_t> testBuf(hunkSize);

	if (chd_read(chd, targetHunk, testBuf.data()) == CHDERR_NONE) {
		const std::uint8_t* s16 = testBuf.data() + (sectorIndex * rawSectorSize);
		std::vector<std::uint32_t> candidates = (rawSectorSize == 2352) ? std::vector<std::uint32_t>{16, 24} : std::vector<std::uint32_t>{0, 16, 24};

		for (std::uint32_t off : candidates) {
			if (std::memcmp(s16 + off + 1, "CD001", 5) == 0) {
				return off;
			}
		}
	}
	return (rawSectorSize == 2352) ? 16 : 0;

}

/** @brief Removes an incomplete output without throwing during cleanup. */
static bool discardChdOutput(std::ofstream& output, const std::string& path) {

	if (output.is_open()) output.close();
	std::error_code ec;
	fs::remove(path, ec);
	return false;

}

/**
 * @brief Performs single-threaded, buffered writing for CHD to ISO conversion.
 *
 * Used for smaller files (≤ 1 GiB) or when parallel conversion is disabled. Decompresses
 * hunks sequentially, extracts user data sectors based on the detected offset,
 * and streams them to disk in batches of whole hunks (up to 1 MiB, or one
 * hunk if larger). The final batch contains only valid user data.
 *
 * On any failure (cancellation, CHD read error, or write error such as a full
 * disk) the partial output file is removed.
 *
 * @param rawChd         Pointer to the opened CHD file.
 * @param isoPath        Path where the output ISO file will be written.
 * @param hunkSize       Size of each hunk in bytes.
 * @param rawSectorSize  Size of each raw sector in bytes.
 * @param userDataOffset Offset of user data within each sector.
 * @param totalHunks     Number of hunks containing output sectors.
 * @param totalUserData  Exact output byte count, excluding trailing padding.
 * @param completedBytes Optional atomic counter updated with bytes written.
 *
 * @return true if conversion completed successfully, false on error or user cancellation.
 */
static bool convertSingleThreaded(chd_file* rawChd, const std::string& isoPath, std::uint32_t hunkSize,
                                  std::uint32_t rawSectorSize, std::uint32_t sectorsPerHunk,
                                  std::uint32_t userDataOffset, std::uint32_t totalHunks,
                                  std::uint64_t totalUserData, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled) {

	std::vector<std::uint8_t> hunkBuffer(hunkSize);
	const std::uint32_t userDataPerHunk = sectorsPerHunk * kUserDataSize;
	constexpr std::uint32_t kBatchBytes = 1024 * 1024;
	const auto batchHunks = std::min(totalHunks, std::max(1u, kBatchBytes / userDataPerHunk));
	std::vector<std::uint8_t> batch(static_cast<std::size_t>(batchHunks) * userDataPerHunk);
	std::size_t batchUsed = 0;
	std::ofstream isoFile(isoPath, std::ios::binary | std::ios::trunc);
	if (!isoFile) return false;

	for (std::uint32_t hunk = 0; hunk < totalHunks; ++hunk) {
		if (GlobalState::observeCancellation(cancelled)) {
			return discardChdOutput(isoFile, isoPath);
		}
		if (chd_read(rawChd, hunk, hunkBuffer.data()) != CHDERR_NONE) {
			return discardChdOutput(isoFile, isoPath);
		}

		const std::uint64_t offset = static_cast<std::uint64_t>(hunk) * userDataPerHunk;
		const auto bytes = static_cast<std::uint32_t>(std::min<std::uint64_t>(userDataPerHunk, totalUserData - offset));
		std::uint8_t* dest = batch.data() + batchUsed;
		for (std::uint32_t s = 0; s < bytes / kUserDataSize; ++s) {
			const std::uint8_t* src = hunkBuffer.data() + (s * rawSectorSize);
			std::memcpy(dest, src + userDataOffset, kUserDataSize);
			dest += kUserDataSize;
		}
		batchUsed += bytes;
		if (batchUsed == batch.size() || hunk + 1 == totalHunks) {
			if (!isoFile.write(reinterpret_cast<const char*>(batch.data()), batchUsed)) {
				return discardChdOutput(isoFile, isoPath);
			}
			batchUsed = 0;
		}
		if (completedBytes)
		    completedBytes->fetch_add(bytes, std::memory_order_relaxed);
	}

	// close() flushes the remaining buffered data; a failure here (e.g. full
	// disk on the final flush) must also be reported.
	isoFile.close();
	if (isoFile.fail()) {
		return discardChdOutput(isoFile, isoPath);
	}
	return true;

}

/**
 * @brief Extracts user data sectors from a decompressed CHD hunk into a contiguous buffer.
 *
 * @param hunkBuffer     Source buffer containing one decompressed raw hunk.
 * @param userDataBuffer Destination buffer sized to hold all user data sectors in the hunk.
 * @param rawSectorSize  Byte stride between consecutive raw sectors within the hunk.
 * @param sectorsPerHunk Number of valid sectors to extract from this hunk.
 * @param userDataOffset Byte offset of user data within each raw sector.
 */
static void extractHunkUserData(const std::uint8_t* hunkBuffer, std::uint8_t* userDataBuffer,
                                std::uint32_t rawSectorSize, std::uint32_t sectorsPerHunk,
                                std::uint32_t userDataOffset) {

	std::uint8_t* dest = userDataBuffer;
	for (std::uint32_t s = 0; s < sectorsPerHunk; ++s) {
		const std::uint8_t* src = hunkBuffer + (s * rawSectorSize);
		std::memcpy(dest, src + userDataOffset, kUserDataSize);
		dest += kUserDataSize;
	}

}

/** @brief Writes a contiguous batch independently at its designated file offset. */
static bool writeChdBatch(const HunkWorkerContext& ctx, const std::uint8_t* data,
                          std::size_t bytes, std::uint64_t offset) {

	std::size_t done = 0;
	while (done < bytes) {
		if (ctx.errorOccurred.load(std::memory_order_relaxed) ||
		    GlobalState::observeCancellation(ctx.cancelled)) return false;

		const auto written = posix::pwrite(ctx.outputFd, data + done, bytes - done,
		    static_cast<posix::off_t>(offset + done));
		if (written < 0 && posix::error() == posix::kEINTR) continue;
		if (written <= 0 || static_cast<std::size_t>(written) > bytes - done) return false;
		done += static_cast<std::size_t>(written);
	}
	if (ctx.completedBytes) ctx.completedBytes->fetch_add(bytes, std::memory_order_relaxed);
	return true;

}

/**
 * @brief Worker routine that decompresses and writes a contiguous hunk range to the output file.
 *
 * Opens an independent `chd_file` handle per worker because `libchdr` handles are not
 * thread-safe, then writes extracted user data at its designated file offset.
 *
 * @param ctx Worker range, layout configuration, output buffer, and shared synchronization state.
 */
static void processHunkRangeWorker(const HunkWorkerContext& ctx) {

	chd_file* threadChd = nullptr;
	if (chd_open(ctx.chdPath.c_str(), CHD_OPEN_READ, nullptr, &threadChd) != CHDERR_NONE) {
		ctx.errorOccurred.store(true, std::memory_order_relaxed);
		return;
	}
	ChdFilePtr threadChdPtr(threadChd);

	const std::uint32_t userDataPerHunk = ctx.config.sectorsPerHunk * kUserDataSize;
	constexpr std::uint32_t kBatchBytes = 1024 * 1024;
	const auto batchHunks = std::min(ctx.endHunk - ctx.startHunk,
	    std::max(1u, kBatchBytes / userDataPerHunk));
	std::vector<std::uint8_t> hunkBuffer(ctx.config.hunkSize);
	std::vector<std::uint8_t> batch(static_cast<std::size_t>(batchHunks) * userDataPerHunk);
	std::uint64_t batchOffset = static_cast<std::uint64_t>(ctx.startHunk) * userDataPerHunk;
	std::size_t batchUsed = 0;

	for (std::uint32_t hunk = ctx.startHunk;
	     hunk < ctx.endHunk && !ctx.errorOccurred.load(std::memory_order_relaxed); ++hunk) {
		if (GlobalState::observeCancellation(ctx.cancelled) ||
		    chd_read(threadChd, hunk, hunkBuffer.data()) != CHDERR_NONE) {
			ctx.errorOccurred.store(true, std::memory_order_relaxed);
			return;
		}

		const std::uint64_t offset = static_cast<std::uint64_t>(hunk) * userDataPerHunk;
		const auto bytes = static_cast<std::uint32_t>(std::min<std::uint64_t>(userDataPerHunk, ctx.totalUserData - offset));
		extractHunkUserData(hunkBuffer.data(), batch.data() + batchUsed,
		                    ctx.config.rawSectorSize, bytes / kUserDataSize,
		                    ctx.config.userDataOffset);
		batchUsed += bytes;
		if (batchUsed == batch.size() || hunk + 1 == ctx.endHunk) {
			if (!writeChdBatch(ctx, batch.data(), batchUsed, batchOffset)) {
				ctx.errorOccurred.store(true, std::memory_order_relaxed);
				return;
			}
			batchOffset += batchUsed;
			batchUsed = 0;
		}
	}

}

/**
 * @brief Decompresses two disjoint hunk ranges in parallel using positional writes.
 *
 * Each worker owns a libchdr handle and its buffers, and writes to disjoint
 * file offsets without sharing a stream position or a write mutex. The calling
 * pool worker processes one range; a single additional jthread processes the other.
 * The jthread is joined before closing the output. Unlike mmap, allocation
 * failures are reported through the write result rather than SIGBUS.
 */
static bool convertMultiThreaded(const std::string& chdPath, const std::string& isoPath,
                                 const HunkConvertParams& params,
                                 std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled) {

	if (params.totalUserData > static_cast<std::uint64_t>(std::numeric_limits<posix::off_t>::max())) return false;
	const int outputFd = posix::open(isoPath.c_str(), posix::kO_WRONLY | posix::kO_CREAT |
	    posix::kO_TRUNC | posix::kO_CLOEXEC, 0666);
	if (outputFd < 0) return false;
	std::atomic<bool> errorOccurred{false};

	const std::uint32_t midpoint = params.totalHunks / 2 + params.totalHunks % 2;
	const auto runRange = [&](std::uint32_t start, std::uint32_t end) {
		if (start >= end) return;
		try {
			const HunkWorkerContext ctx{chdPath, outputFd, start, end,
			    params.extract, params.totalUserData, completedBytes, errorOccurred, cancelled};
			processHunkRangeWorker(ctx);
		} catch (...) {
			errorOccurred.store(true, std::memory_order_relaxed);
		}
	};
	try {
		std::jthread worker(runRange, midpoint, params.totalHunks);
		runRange(0, midpoint);
	} catch (...) {
		errorOccurred.store(true, std::memory_order_relaxed);
	} // The extra worker has joined before closing or removing the output.

	const bool closeFailed = posix::close(outputFd) != 0;
	if (closeFailed || errorOccurred.load() || GlobalState::observeCancellation(cancelled)) {
		std::error_code ec;
		fs::remove(isoPath, ec);
		return false;
	}
	return true;

}

/**
 * @brief Converts a CHD (Compressed Hunks of Data) file to a raw ISO image.
 *
 * This function handles multiple CD-ROM sector layouts commonly found in CHD files:
 * - 2048 bytes/sector: Standard ISO (user data only, offset 0)
 * - 2352 bytes/sector: Raw Mode 1 (offset 16) or Mode 2 Form 1 (offset 24)
 * - 2448 bytes/sector: Raw with subchannel data (legacy offset 24) or cooked (modern offset 0)
 *
 * Detection is performed by reading logical sector 16 (the ISO9660 Primary Volume
 * Descriptor) and locating the "CD001" signature to determine the correct user
 * data offset for this specific image. This unified approach works for both
 * legacy CHDs (created with older tools) and modern CHDs (e.g., from chdman).
 *
 * Extraction stops at the CHD logical sector count, excluding confirmed trailing
 * track-alignment padding for single-track images.
 *
 * Conversion strategy is chosen based on output ISO size and batch policy:
 * - For files ≤ 1 GiB or when parallel conversion is disabled: single-threaded buffered I/O.
 * - For files > 1 GiB when parallel conversion is allowed: two threads decompress hunks
 *   in parallel, writing independently to disjoint output offsets using positional I/O.
 *
 * @param chdPath        Path to the source CHD file.
 * @param isoPath        Path where the output ISO file will be written.
 * @param completedBytes Optional atomic counter updated with the number of
 *                       user data bytes written so far. Useful for progress
 *                       reporting. May be nullptr.
 * @param workerBudget   Shared extra-worker budget (null disables parallel conversion).
 *
 * @return true if conversion completed successfully, false on error or cancellation.
 *
 * @note The conversion can be cancelled by setting GlobalState::g_operationCancelled to true.
 *       On cancellation or any error, the partial ISO file is removed.
 *
 * @note For parallel conversions, two independent CHD handles are opened internally;
 *       the original handle is used only for header reading and offset detection.
 *
 * @see GlobalState::g_operationCancelled Global cancellation flag.
 */
bool convertChdToIso(const std::string& chdPath, const std::string& isoPath,
                     std::atomic<std::size_t>* completedBytes, ChdWorkerBudget* workerBudget, std::atomic<bool>* cancelled) {

	if (GlobalState::observeCancellation(cancelled)) return false;

	chd_file* rawChd = nullptr;
	if (chd_open(chdPath.c_str(), CHD_OPEN_READ, nullptr, &rawChd) != CHDERR_NONE)
	    return false;
	ChdFilePtr chd(rawChd);
	auto params = chdConversionParams(chd.get());
	if (!params) return false;
	auto& layout = params->extract;
	layout.userDataOffset = detectUserDataOffset(chd.get(), layout.hunkSize,
	                                            layout.rawSectorSize, layout.sectorsPerHunk);

	const std::uint64_t ONE_GB = 1ULL << 30;
	ChdWorkerBudget::Permit permit(params->totalUserData > ONE_GB && params->totalHunks > 1
	                               ? workerBudget : nullptr);
	if (!permit) {
		return convertSingleThreaded(chd.get(), isoPath, layout.hunkSize, layout.rawSectorSize,
		                             layout.sectorsPerHunk, layout.userDataOffset, params->totalHunks,
		                             params->totalUserData, completedBytes, cancelled);
	}

	return convertMultiThreaded(chdPath, isoPath, *params, completedBytes, cancelled);

}
