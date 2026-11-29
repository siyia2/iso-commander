/* SPDX-License-Identifier: BSD-3-Clause */

#include <errno.h>
#include <stdio.h>
#include <chd.h>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

import std;
import isocmd.core.cancellation;

namespace {
	/// Layout and buffer size parameters for extracting sector user data from CHD hunks.
	struct HunkExtractConfig {
		std::uint32_t hunkSize;       ///< Size of each compressed/decompressed hunk in bytes.
		std::uint32_t rawSectorSize;  ///< Size of each raw sector within a hunk in bytes.
		std::uint32_t sectorsPerHunk; ///< Number of sectors contained in a single hunk.
		std::uint32_t userDataOffset; ///< Byte offset of user payload data inside each raw sector.
	};

	/// Per-worker execution context for parallel hunk decompression and mapping.
	struct HunkWorkerContext {
		const std::string& chdPath;            ///< Path to the source CHD file.
		void* mapped;                          ///< Writable memory-mapped output buffer.
		std::uint32_t startHunk;                    ///< Inclusive starting hunk index for the worker.
		std::uint32_t endHunk;                      ///< Exclusive ending hunk index for the worker.
		HunkExtractConfig config;              ///< Sector layout and hunk extraction configuration.
		std::uint64_t totalUserData;           ///< Exact output size, excluding trailing padding.
		std::atomic<std::size_t>* completedBytes = nullptr; ///< Optional atomic counter of bytes written.
		std::atomic<bool>& errorOccurred;      ///< Shared flag signaling read, open, or cancel failure.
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

/**
 * @brief Performs single-threaded, buffered writing for CHD to ISO conversion.
 *
 * Used primarily for smaller files (≤ 1 GiB) to minimize overhead. Decompresses
 * hunks sequentially, extracts user data sectors based on the detected offset,
 * and streams them to disk using a buffered ofstream.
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
                                  std::uint64_t totalUserData, std::atomic<std::size_t>* completedBytes) {

	std::ofstream isoFile(isoPath, std::ios::binary | std::ios::trunc);
	if (!isoFile.is_open()) return false;

	std::vector<std::uint8_t> hunkBuffer(hunkSize);
	const std::uint32_t userDataPerHunk = sectorsPerHunk * kUserDataSize;
	std::vector<std::uint8_t> hunkUserData(userDataPerHunk);

	for (std::uint32_t hunk = 0; hunk < totalHunks; ++hunk) {
		if (GlobalState::g_operationCancelled.load()) {
			isoFile.close();
			fs::remove(isoPath);
			return false;
		}
		if (chd_read(rawChd, hunk, hunkBuffer.data()) != CHDERR_NONE) {
			isoFile.close();
			fs::remove(isoPath);
			return false;
		}

		const std::uint64_t offset = static_cast<std::uint64_t>(hunk) * userDataPerHunk;
		const auto bytes = static_cast<std::uint32_t>(std::min<std::uint64_t>(userDataPerHunk, totalUserData - offset));
		std::uint8_t* dest = hunkUserData.data();
		for (std::uint32_t s = 0; s < bytes / kUserDataSize; ++s) {
			const std::uint8_t* src = hunkBuffer.data() + (s * rawSectorSize);
			std::memcpy(dest, src + userDataOffset, kUserDataSize);
			dest += kUserDataSize;
		}
		isoFile.write(reinterpret_cast<const char*>(hunkUserData.data()), bytes);
		if (!isoFile) {
			isoFile.close();
			fs::remove(isoPath);
			return false;
		}
		if (completedBytes)
		    completedBytes->fetch_add(bytes, std::memory_order_relaxed);
	}

	// close() flushes the remaining buffered data; a failure here (e.g. full
	// disk on the final flush) must also be reported.
	isoFile.close();
	if (isoFile.fail()) {
		fs::remove(isoPath);
		return false;
	}
	return true;

}

/**
 * @brief Reserves disk space for the output file so that later writes through
 *        the memory mapping cannot fail with SIGBUS on a full disk.
 *
 * Uses posix_fallocate() where available. If the filesystem does not support
 * allocation, falls back to ftruncate() (sparse file).
 *
 * @return true on success, false if the space could not be reserved (e.g. ENOSPC).
 */
static bool reserveFileSpace(int fd, std::uint64_t size) {

#if defined(__linux__)
	int rc = ::posix_fallocate(fd, 0, static_cast<off_t>(size));
	if (rc == 0) return true;
	if (rc != EOPNOTSUPP && rc != EINVAL && rc != ENOSYS) return false;
	// Filesystem can't preallocate: fall through to the sparse fallback.
#endif
	return ::ftruncate(fd, static_cast<off_t>(size)) == 0;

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

/**
 * @brief Worker routine that decompresses and writes a contiguous hunk range to mapped memory.
 *
 * Opens an independent `chd_file` handle per worker because `libchdr` handles are not
 * thread-safe, then copies extracted user data directly into the shared memory mapping.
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
	std::vector<std::uint8_t> hunkBuffer(ctx.config.hunkSize);
	std::vector<std::uint8_t> userDataBuffer(userDataPerHunk);

	for (std::uint32_t hunk = ctx.startHunk;
		 hunk < ctx.endHunk && !ctx.errorOccurred.load(std::memory_order_relaxed);
		 ++hunk) {
		if (GlobalState::g_operationCancelled.load() ||
		    chd_read(threadChd, hunk, hunkBuffer.data()) != CHDERR_NONE) {
			ctx.errorOccurred.store(true, std::memory_order_relaxed);
			return;
		}

		const std::uint64_t offset = static_cast<std::uint64_t>(hunk) * userDataPerHunk;
		const auto bytes = static_cast<std::uint32_t>(std::min<std::uint64_t>(userDataPerHunk, ctx.totalUserData - offset));
		extractHunkUserData(hunkBuffer.data(), userDataBuffer.data(),
		                    ctx.config.rawSectorSize, bytes / kUserDataSize,
		                    ctx.config.userDataOffset);
		std::memcpy(static_cast<char*>(ctx.mapped) + offset, userDataBuffer.data(), bytes);

		if (ctx.completedBytes) {
			ctx.completedBytes->fetch_add(bytes, std::memory_order_relaxed);
		}
	}

}

/**
 * @brief Creates, pre-allocates, and memory-maps the destination ISO file.
 *
 * Removes any partially created file at `isoPath` if pre-allocation or `mmap` fails.
 *
 * @param isoPath       Path where the output ISO file will be created.
 * @param totalUserData Total size of the output file and mapping in bytes.
 * @return Non-null mapping pointer on success, or `nullptr` on failure.
 */
static void* createAndMapOutputFile(const std::string& isoPath, std::uint64_t totalUserData) {

	const int fd = ::open(isoPath.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd == -1) {
		return nullptr;
	}

	if (!reserveFileSpace(fd, totalUserData)) {
		::close(fd);
		fs::remove(isoPath);
		return nullptr;
	}

	void* mapped = ::mmap(nullptr, totalUserData, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	::close(fd);
	if (mapped == MAP_FAILED) {
		fs::remove(isoPath);
		return nullptr;
	}

	return mapped;

}

/**
 * @brief Performs two-threaded, memory-mapped writing for CHD to ISO conversion.
 *
 * Used for large files (greater than 1 GiB). Pre-allocates and memory-maps the output file,
 * then spawns two independent worker threads. Because `libchdr` handles are not
 * thread-safe, each thread opens its own independent CHD handle, decompresses
 * its assigned range of hunks in parallel, and writes directly into the
 * memory-mapped file region.
 *
 * Disk space is reserved up front (`posix_fallocate`) so that a full disk results
 * in a clean failure rather than `SIGBUS` during the copy.
 *
 * @param chdPath        Path to the source CHD file.
 * @param isoPath        Path where the output ISO file will be written.
 * @param params         CHD layout, total hunk count, and total output byte size.
 * @param completedBytes Optional atomic counter updated with bytes written.
 *
 * @return `true` if conversion completed successfully, `false` on error or user cancellation.
 */
static bool convertMultiThreaded(const std::string& chdPath, const std::string& isoPath,
                                 const HunkConvertParams& params,
                                 std::atomic<std::size_t>* completedBytes) {

	void* mapped = createAndMapOutputFile(isoPath, params.totalUserData);
	if (!mapped) {
		return false;
	}

	constexpr unsigned int kNumThreads = 2;
	const std::uint32_t hunksPerThread = (params.totalHunks + kNumThreads - 1) / kNumThreads;
	std::vector<std::thread> threads;
	threads.reserve(kNumThreads);
	std::atomic<bool> errorOccurred{false};

	for (unsigned int t = 0; t < kNumThreads; ++t) {
		const std::uint32_t start = t * hunksPerThread;
		const std::uint32_t end = std::min(start + hunksPerThread, params.totalHunks);
		if (start >= end) {
			continue;
		}

		const HunkWorkerContext ctx{
			chdPath,
			mapped,
			start,
			end,
			params.extract,
			params.totalUserData,
			completedBytes,
			errorOccurred,
		};

		threads.emplace_back([ctx]() {

			processHunkRangeWorker(ctx);

		});
	}

	for (auto& th : threads) {
		if (th.joinable()) {
			th.join();
		}
	}

	::munmap(mapped, params.totalUserData);

	if (errorOccurred.load() || GlobalState::g_operationCancelled.load()) {
		fs::remove(isoPath);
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
 * Conversion strategy is chosen based on the output ISO size:
 * - For files ≤ 1 GiB: a single-threaded, buffered write is used (low overhead).
 * - For files > 1 GiB: two threads decompress hunks in parallel, writing directly
 *   into a memory-mapped output file. This provides a significant speedup without
 *   saturating all CPU cores, leaving system resources available for other tasks.
 *
 * @param chdPath        Path to the source CHD file.
 * @param isoPath        Path where the output ISO file will be written.
 * @param completedBytes Optional atomic counter updated with the number of
 *                       user data bytes written so far. Useful for progress
 *                       reporting. May be nullptr.
 *
 * @return true if conversion completed successfully, false on error or cancellation.
 *
 * @note The conversion can be cancelled by setting GlobalState::g_operationCancelled to true.
 *       On cancellation or any error, the partial ISO file is removed.
 *
 * @note For large files, two independent CHD handles are opened internally;
 *       the original handle is used only for header reading and offset detection.
 *
 * @see GlobalState::g_operationCancelled Global cancellation flag.
 */
bool convertChdToIso(const std::string& chdPath, const std::string& isoPath,
                     std::atomic<std::size_t>* completedBytes) {

	if (GlobalState::g_operationCancelled.load()) return false;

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
	if (params->totalUserData <= ONE_GB) {
		return convertSingleThreaded(chd.get(), isoPath, layout.hunkSize, layout.rawSectorSize,
		                             layout.sectorsPerHunk, layout.userDataOffset, params->totalHunks,
		                             params->totalUserData, completedBytes);
	}

	return convertMultiThreaded(chdPath, isoPath, *params, completedBytes);

}
