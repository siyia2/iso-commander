// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file uif2iso.cpp
 * @brief UIF block decoding and reconstruction of ISO image data.
 */
// Modified for ISO Commander; modified version dated 2026-12-01.
// Copyright 2007,2008 Luigi Auriemma (UIF2ISO).
// Original GPL-2.0-or-later code ported under GPL-3.0-or-later.
// Distributed without warranty; see LICENSE.

/**
 * ISO-only C++ port of the unencrypted data-image path in UIF2ISO 0.1.7a.
 * Reference: https://sources.debian.org/src/uif2iso/0.1.7a-1/src/uif2iso.c
 * Uses ISO Commander's shared dependency-free decompression module.
 * Supports zlib/DEFLATE and LZMA, including optional x86 BCJ filtering.
 * Encryption support has been intentionally omitted.
 * Non-ISO containers and multipart images are not supported.
 */

module isocmd.backend.converters.api;

import std;
import isocmd.backend.converters.decoding.sessions;
import isocmd.backend.converters.decoding.decompression;
import isocmd.backend.infra.cancellation;

namespace uif_codec = isocmd_decompression;

namespace {
	using UifBytes = std::vector<std::uint8_t>;
	constexpr std::uint64_t uifSector = 2048;
	/** @brief Security: 09 — Maximum encoded or decoded UIF index size in bytes. */
	constexpr std::uint64_t indexLimit = 64u << 20;
	/** @brief Security: 09 — Per-buffer limit for a compressed block and its decoded data. */
	constexpr std::uint64_t blockLimit = 256u << 20;
	/** @brief Upstream uses unsigned 32-bit lengths for decoded blocks. */
	constexpr std::uint64_t uifLimit = std::numeric_limits<std::uint32_t>::max();
	constexpr std::uint64_t uifFooterSize = 64;

	/**
	 * @brief Decodes a little-endian UIF integer without packed-structure casts.
	 *
	 * @param[in] bytes Field bytes (at most eight).
	 * @return Decoded unsigned integer.
	 */
	std::uint64_t uifLe(std::span<const std::uint8_t> bytes) {
		std::uint64_t result = 0;
		for (std::size_t i = bytes.size(); i != 0; --i) {
			result = (result << 8) | bytes[i - 1];
		}
		return result;
	}

	/**
	 * @brief Reads an exact byte range from a seekable UIF input stream.
	 *
	 * @param[in,out] input Source binary stream.
	 * @param[in,out] position Known stream position, or empty before the first read.
	 * @param[in] offset Absolute byte offset in the source image.
	 * @param[out] bytes Destination buffer determining the read length.
	 * @return true if any required seek and the read succeed.
	 */
	bool uifRead(std::ifstream& input, std::optional<std::uint64_t>& position,
		std::uint64_t offset, std::span<std::uint8_t> bytes) {
		if ((position != offset && !input.seekg(static_cast<std::streamoff>(offset))) ||
			!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
			return false;
		}
		position = offset + bytes.size();
		return true;
	}

	/**
	 * @brief Validated BBIS footer fields for a 2048-byte-sector ISO data image.
	 */
	struct UifHeader {
		std::uint64_t footer, index, sectors, tail;
		unsigned version;
		/**
		 * Declared image extent, excluding padding after the final sector.
		 */
		/**
		 * @brief Determine the logical byte count represented by the UIF metadata.
		 */
		std::uint64_t outputSize() const { return (sectors - 1) * uifSector + tail; }
	};

	/**
	 * @brief Reads the 64-byte BBIS footer and validates the ISO layout.
	 *
	 * Rejects unsupported image types, sector sizes, invalid index offsets and
	 * encryption selectors. A zero tail length denotes a complete final sector.
	 *
	 * @param[in,out] input Source binary stream.
	 * @return Parsed header, or an empty optional on failure.
	 */
	std::optional<UifHeader> readUifHeader(std::ifstream& input) {
		input.seekg(0, std::ios::end);
		const auto end = input.tellg();
		if (end < static_cast<std::streamoff>(uifFooterSize)) {
			return {};
		}
		const auto footer = static_cast<std::uint64_t>(end) - uifFooterSize;
		std::array<std::uint8_t, uifFooterSize> bytes{};
		std::optional<std::uint64_t> position;
		if (!uifRead(input, position, footer, bytes)) {
			return {};
		}
		const auto field = [&](std::size_t offset, std::size_t size) {
			return uifLe(std::span(bytes).subspan(offset, size));
		};
		if (field(0, 4) != 0x73696262 || field(10, 2) != 8 || field(20, 4) != uifSector) {
			return {};
		}
		const auto version = field(8, 2), sectors = field(16, 4), tail = field(24, 4), index = field(28, 8);
		if (!sectors || tail > uifSector || index > footer || footer - index < 16) {
			return {};
		}
		// Match upstream key selection: key2 == 2 always enables encryption;
		// otherwise only key1 values 1–16 in version 2+ select a fixed key.
		if (bytes[57] == 2 || (version >= 2 && bytes[56] && bytes[56] <= 0x10)) {
			return {};
		}
		return UifHeader{footer, index, sectors, tail ? tail : uifSector, static_cast<unsigned>(version)};
	}

	/**
	 * @brief Expand a UIF LZMA block using the encoded decoder properties.
	 */
	bool decodeUifLzma(uif_codec::CLzmaDec& decoder,
		std::span<const std::uint8_t> input, std::span<std::uint8_t> output) {
		// UIF stores a filter byte, five LZMA properties and eight size bytes.
		// Filter 1 is the x86 BCJ filter; other filter identifiers are unsupported.
		if (input.size() < 19 || input[0] > 1 || output.empty()) {
			return false;
		}
		if (uif_codec::LzmaDec_Allocate(&decoder, input.data() + 1, uif_codec::LZMA_PROPS_SIZE) != uif_codec::SZ_OK) {
			return false;
		}
		uif_codec::LzmaDec_Init(&decoder);
		if (uif_codec::lzma_decode_full(&decoder, input.data() + 14, input.size() - 14,
				output.data(), output.size()) != output.size()) {
			return false;
		}
		if (input[0] == 1) {
			uif_codec::decodeX86Bcj(output);
		}
		return true;
	}

	/**
	 * @brief Decodes a compressed index or data block into its expected size.
	 *
	 * Versions below 3 use zlib-framed DEFLATE; versions 3 and above use LZMA,
	 * optionally with the x86 BCJ filter. The codecs are provided by the shared decompression module.
	 *
	 * @param[in] header Parsed UIF header selecting the compression algorithm.
	 * @param[in,out] decoder Reusable LZMA storage, reset for each stream.
	 * @param[in] input Encoded bytes.
	 * @param[out] output Pre-sized destination buffer for the decoded bytes.
	 * @return true if the shared decoder succeeds.
	 */
	bool uifDecode(const UifHeader& header, uif_codec::CLzmaDec& decoder,
		const UifBytes& input, UifBytes& output) {
		return header.version < 3 ? uif_codec::decodeZlib(input, output) : decodeUifLzma(decoder, input, output);
	}

	/**
	 * @brief Decoded 24-byte BLHR entry describing one input/output block.
	 */
	struct UifBlock {
		std::uint64_t offset, stored, sector, count, type;
	};

	/**
	 * @brief Validates a block's source range, sector range and storage type.
	 *
	 * Decoded lengths must fit upstream's unsigned 32-bit representation.
	 *
	 * @par Security: 09 — Block allocation limits
	 * Type 5 needs complete input and output buffers. Reject either size above
	 * 256 MiB before resizing. Stored and zero-fill blocks stream in bounded
	 * chunks and do not need this additional limit.
	 * Types 1, 3 and 5 denote stored, zero-filled and compressed blocks.
	 *
	 * @param[in] block Decoded BLHR entry.
	 * @param[in] h Validated UIF header.
	 * @return true if the block meets the supported layout constraints.
	 */
	bool validUifBlock(const UifBlock& block, const UifHeader& h) {
		if (!block.count || block.sector >= h.sectors || block.count > h.sectors - block.sector ||
			block.count * uifSector > uifLimit || block.stored > uifLimit ||
			(block.stored && (block.offset > h.index || block.stored > h.index - block.offset))) {
			return false;
		}
		if (block.type == 1) {
			return block.stored <= block.count * uifSector;
		}
		if (block.type == 3) {
			return true; // upstream ignores the stored payload
		}
		return block.type == 5 && block.stored != 0 && block.stored <= blockLimit &&
			block.count * uifSector <= blockLimit;
	}

	/**
	 * @brief Reads the BLHR header and obtains the raw or decompressed index table.
	 *
	 * @par Security: 09 — Index allocation limits
	 * Check the entry count against the 64 MiB limit divided by the 24-byte
	 * record size before multiplication. Bound the encoded payload separately
	 * and require it to fit before the footer.
	 *
	 * @param[in,out] input Source binary stream.
	 * @param[in] h Validated UIF header containing the index offset.
	 * @return Decoded index bytes, or an empty optional on failure.
	 */
	std::optional<UifBytes> readUifTable(std::ifstream& input, const UifHeader& h) {
		std::array<std::uint8_t, 16> bytes{};
		std::optional<std::uint64_t> position;
		if (!uifRead(input, position, h.index, bytes)) {
			return {};
		}
		const auto field = [&](std::size_t off) { return uifLe(std::span(bytes).subspan(off, 4)); };
		const auto stored = field(4), compressed = field(8), count = field(12);
		if (field(0) != 0x72686c62 || stored < 8 || !count || count > indexLimit / 24) {
			return {};
		}
		const auto size = count * 24;
		const auto payload = compressed ? stored - 8 : size;
		if (!payload || payload > indexLimit || payload > h.footer - h.index - 16) {
			return {};
		}
		UifBytes table(static_cast<std::size_t>(size));
		if (compressed) {
			uif_codec::CLzmaDec decoder{};
			UifBytes encoded(static_cast<std::size_t>(payload));
			if (!uifRead(input, position, h.index + 16, encoded) || !uifDecode(h, decoder, encoded, table)) {
				return {};
			}
		} else if (!uifRead(input, position, h.index + 16, table)) {
			return {};
		}
		return table;
	}

	/**
	 * @brief Parses and validates each 24-byte index entry in its original order.
	 *
	 * Sparse, overlapping and unordered sector ranges are permitted. Keeping the
	 * index order preserves upstream's last-write-wins semantics for overlaps.
	 *
	 * @param[in] table Decoded index table containing complete entries.
	 * @param[in] h Validated UIF header.
	 * @return Validated block list, or an empty optional on failure.
	 */
	std::optional<std::vector<UifBlock>> parseUifBlocks(const UifBytes& table, const UifHeader& h) {
		std::vector<UifBlock> blocks;
		blocks.reserve(table.size() / 24);
		for (std::size_t pos = 0; pos < table.size(); pos += 24) {
			const auto entry = std::span(table).subspan(pos, 24);
			const UifBlock block{uifLe(entry.first(8)), uifLe(entry.subspan(8, 4)),
				uifLe(entry.subspan(12, 4)), uifLe(entry.subspan(16, 4)), uifLe(entry.last(4))};
			if (!validUifBlock(block, h)) {
				return {};
			}
			blocks.push_back(block);
		}
		return blocks;
	}

	/**
	 * @brief Loads and validates the complete UIF block index.
	 *
	 * @param[in,out] input Source binary stream.
	 * @param[in] h Validated UIF header.
	 * @return Block descriptors in index order, or an empty optional on failure.
	 */
	std::optional<std::vector<UifBlock>> readUifIndex(std::ifstream& input, const UifHeader& h) {
		const auto table = readUifTable(input, h);
		if (!table) {
			return {};
		}
		return parseUifBlocks(*table, h);
	}

	/**
	 * @brief Computes the writable block length, excluding final-sector padding.
	 *
	 * @param[in] h Validated UIF header.
	 * @param[in] block Validated block descriptor.
	 * @return Number of bytes to write at the block's output offset.
	 */
	std::uint64_t uifBlockSize(const UifHeader& h, const UifBlock& block) {
		return std::min(block.count * uifSector, h.outputSize() - block.sector * uifSector);
	}

	/**
	 * @brief Streams stored or zero-filled blocks using a buffer of at most 1 MiB.
	 *
	 * Stored blocks are zero-padded as needed. Zero-filled blocks overwrite even
	 * previously written sectors, preserving upstream's last-write-wins order.
	 *
	 * @param[in,out] input Source binary stream.
	 * @param[in,out] output Destination stream positioned at the block offset.
	 * @param[in] block Validated stored or zero-filled block descriptor.
	 * @param[in,out] inputPosition Known source stream position.
	 * @param[in,out] buffer Streaming storage shared across blocks of this image.
	 * @param[in] size Writable length after final-sector padding is excluded.
	 * @param[in,out] cancelled Optional per-operation cancellation latch.
	 * @return true on success, false on I/O failure or cancellation.
	 */
	bool writeUifStored(std::ifstream& input, std::fstream& output, const UifBlock& block,
		std::optional<std::uint64_t>& inputPosition, UifBytes& buffer, std::uint64_t size,
		std::atomic<bool>* cancelled) {
		const auto capacity = static_cast<std::size_t>(std::min<std::uint64_t>(size, 1024 * 1024));
		if (buffer.size() < capacity) {
			buffer.resize(capacity);
		}
		const auto stored = block.type == 1 ? block.stored : 0;
		for (std::uint64_t pos = 0; pos < size;) {
			if (GlobalState::observeCancellation(cancelled)) {
				return false;
			}
			const auto length = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), size - pos));
			const auto raw = static_cast<std::size_t>(pos < stored ? std::min<std::uint64_t>(length, stored - pos) : 0);
			if (raw && !uifRead(input, inputPosition, block.offset + pos, std::span(buffer).first(raw))) {
				return false;
			}
			std::ranges::fill(std::span(buffer).subspan(raw, length - raw), 0);
			if (!output.write(reinterpret_cast<const char*>(buffer.data()), length)) {
				return false;
			}
			pos += length;
		}
		return true;
	}

	/**
	 * @brief Reconstructs the ISO by writing validated blocks at their sector offsets.
	 *
	 * Compressed blocks are decoded in memory; stored and zero-filled blocks are
	 * streamed. Sequential reads and writes reuse the stream positions; sparse
	 * and unordered blocks still seek as needed. Index order is preserved and
	 * unwritten holes remain zero-filled.
	 * Progress counts logical file growth rather than counting overlaps twice.
	 *
	 * @param[in,out] input Source binary stream.
	 * @param[in,out] output Destination binary stream.
	 * @param[in] h Validated UIF header.
	 * @param[in] blocks Validated block descriptors in original index order.
	 * @param[in,out] completed Optional atomic counter for logical output bytes.
	 * @param[in,out] cancelled Optional per-operation cancellation latch.
	 * @return true on successful extraction, false on I/O, decoding or cancellation failure.
	 */
	bool unpackUif(std::ifstream& input, std::fstream& output, const UifHeader& h,
		const std::vector<UifBlock>& blocks, std::atomic<std::size_t>* completed,
		std::atomic<bool>* cancelled) {
		uif_codec::CLzmaDec decoder{};
		UifBytes encoded, decoded, buffer;
		std::optional<std::uint64_t> inputPosition;
		std::uint64_t extent = 0, outputPosition = 0;
		for (const auto& block : blocks) {
			if (GlobalState::observeCancellation(cancelled)) {
				return false;
			}
			const auto offset = block.sector * uifSector;
			const auto size = uifBlockSize(h, block);
			if (outputPosition != offset && !output.seekp(static_cast<std::streamoff>(offset))) {
				return false;
			}
			if (block.type == 5) {
				encoded.resize(static_cast<std::size_t>(block.stored));
				decoded.resize(static_cast<std::size_t>(block.count * uifSector));
				if (!uifRead(input, inputPosition, block.offset, encoded) || !uifDecode(h, decoder, encoded, decoded) ||
					GlobalState::observeCancellation(cancelled) ||
					!output.write(reinterpret_cast<const char*>(decoded.data()), static_cast<std::streamsize>(size))) {
					return false;
				}
			} else if (!writeUifStored(input, output, block, inputPosition, buffer, size, cancelled)) {
				return false;
			}
			outputPosition = offset + size;
			// Report logical file growth, including sparse holes, without counting overlaps twice.
			const auto next = std::max(extent, offset + size);
			if (completed) {
				completed->fetch_add(static_cast<std::size_t>(next - extent), std::memory_order_relaxed);
			}
			extent = next;
		}
		return true;
	}
} // namespace

/**
 * @brief Estimates the reconstructed ISO size from the validated block index.
 *
 * Uses the highest written byte extent, including sparse holes and excluding
 * final-sector padding, without decompressing the image's data blocks.
 *
 * @param[in] path Filesystem path to the source UIF image.
 * @return Estimated output size in bytes, or zero on failure.
 */
std::size_t estimateUifIsoBytes(const std::string& path) {
	try {
		std::ifstream input(path, std::ios::binary);
		if (!input) {
			return 0;
		}
		const auto h = readUifHeader(input);
		if (!h || h->outputSize() > std::numeric_limits<std::size_t>::max()) {
			return 0;
		}
		const auto blocks = readUifIndex(input, *h);
		if (!blocks) {
			return 0;
		}
		std::uint64_t extent = 0;
		for (const auto& block : *blocks) {
			extent = std::max(extent, block.sector * uifSector + uifBlockSize(*h, block));
		}
		return static_cast<std::size_t>(extent);
	} catch (const std::exception&) {
		return 0;
	}
}

/**
 * @brief Converts an unencrypted ISO-type UIF image into an ISO file.
 *
 * Validates the footer and index before opening the destination, rejects
 * source/destination aliasing, and observes cancellation during extraction.
 * After successful destination creation, failed or cancelled output is removed.
 * Existing destinations are truncated; overwrite policy belongs to the caller.
 *
 * @param[in] path Filesystem path to the source UIF image.
 * @param[in] destination Filesystem path to the output ISO.
 * @param[in,out] completedBytes Optional atomic logical output-byte counter.
 * @param[in,out] cancelled Optional per-operation cancellation latch.
 * @return true if extraction and output close succeed without cancellation.
 */
bool convertUifToIso(const std::string& path, const std::string& destination,
	std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled) {
	if (GlobalState::observeCancellation(cancelled)) {
		return false;
	}
	std::error_code ec;
	if (std::filesystem::equivalent(path, destination, ec)) {
		return false;
	}
	bool created = false;
	try {
		std::ifstream input(path, std::ios::binary);
		if (!input) {
			return false;
		}
		const auto h = readUifHeader(input);
		if (!h || h->outputSize() > std::numeric_limits<std::size_t>::max()) {
			return false;
		}
		const auto blocks = readUifIndex(input, *h);
		if (!blocks || GlobalState::observeCancellation(cancelled)) {
			return false;
		}
		std::fstream output(destination, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
		if (!output) {
			return false;
		}
		created = true;
		const bool ok = unpackUif(input, output, *h, *blocks, completedBytes, cancelled) &&
			isocmd_sessions::Image::finishFlat(output, cancelled);
		output.close();
		if (ok && output && !GlobalState::observeCancellation(cancelled)) {
			return true;
		}
	} catch (const std::exception&) {
		// Report failures through the existing conversion progress/status path.
	}
	if (created) {
		std::filesystem::remove(destination, ec);
	}
	return false;
}
