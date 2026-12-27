// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file detection.cpp
 * @brief ISO 9660/UDF recognition and multi-encoding Windows signature scanning.
 */

module;

#include <emmintrin.h>

module isocmd.backend.write2usb.iso.detection;

import std;
import isocmd.backend.platform.posix;

namespace {
	/**
	 * ISO detection
	 */

	/**
	 * ISO 9660 / UDF volume recognition
	 */
	namespace iso_layout {
		constexpr std::size_t kSectorSize  = 2048;
		constexpr std::size_t kVrsStart    = 16 * kSectorSize; /**< 0x8000: first volume descriptor. */
		constexpr int         kVrsSectors  = 8; /**< Sectors 16–23 are examined. */
		constexpr std::size_t kIdOffset    = 1; /**< Identifier follows the type byte. */
		constexpr std::size_t kIdLength    = 5;
		constexpr std::size_t kHeaderSize  = kIdOffset + kIdLength;
		constexpr std::uint8_t kTypePrimary = 0x01; /**< Primary Volume Descriptor. */

		/**
		 * @brief Recognizes the ISO 9660 and UDF volume descriptors used to identify disc images.
		 * Accepts ISO 9660 primary descriptors (type 0x01, CD001) and UDF NSR02/NSR03.
		 */
		constexpr bool isAcceptedDescriptor(std::uint8_t type, std::string_view id) {
			return (type == kTypePrimary && id == "CD001") ||
				id == "NSR02" || id == "NSR03";
		}

		/**
		 * @brief Recognizes CD001, BEA01 and TEA01 entries that can be skipped while
		 * searching for a UDF volume descriptor. An unknown identifier ends the scan.
		 */
		constexpr bool isRecognitionSequenceId(std::string_view id) {
			return id == "CD001" || id == "BEA01" || id == "TEA01";
		}

		/**
		 * @brief Checks the descriptor at sector 16, if the mapped region contains it.
		 */
		bool hasValidVolumeHeader(const char* addr, std::size_t mapSize) {
			if (mapSize < kVrsStart + kHeaderSize) {
				return false;
			}
			const auto type = static_cast<std::uint8_t>(addr[kVrsStart]);
			const std::string_view id(addr + kVrsStart + kIdOffset, kIdLength);
			return isAcceptedDescriptor(type, id);
		}
	} // namespace iso_layout

	/**
	 * @brief Shift-And masks for a lowercase ASCII filename in three encodings.
	 *
	 * One bit represents one byte position. The three encodings occupy consecutive
	 * ranges separated by unused bits, so matches cannot cross between ranges.
	 */
	struct Signature {
		std::array<std::uint64_t, 256> matches{};
		std::uint64_t starts = 0;
		std::uint64_t ends = 0;

		/**
		 * @brief Compile ASCII, UTF-16LE and UTF-16BE patterns at build time.
		 */
		consteval explicit Signature(std::string_view name) {
			if (name.empty() || name.size() > 12) {
				throw "Invalid signature length";
			}
			std::uint64_t bit = 1;
			auto add = [&](unsigned char byte) {
				matches[byte] |= bit;
				if (byte >= 'a' && byte <= 'z') {
					matches[byte - 'a' + 'A'] |= bit;
				}
				bit <<= 1;
			};

			// Enumerate ASCII and both UTF-16 byte orders for each boot filename.
			enum Encoding { Ascii, LittleEndian, BigEndian };
			for (auto encoding : {Ascii, LittleEndian, BigEndian}) {
				starts |= bit;
				for (auto byte : name) {
					if (encoding == BigEndian) {
						add(0);
					}
					add(byte);
					if (encoding == LittleEndian) {
						add(0);
					}
				}
				ends |= bit >> 1;
				bit <<= 1;
			}
		}

		/**
		 * @brief Advance all partial matches and start new ones at this byte.
		 */
		bool advance(std::uint64_t& state, unsigned char byte) const {
			state = ((state << 1) | starts) & matches[byte];
			return state & ends;
		}
	};

	/**
	 * @brief Find both signatures in any order. The bootmgr prefix also covers bootmgr.efi.
	 */
	bool hasWindowsFiles(std::string_view bytes) {
		static constexpr Signature image("boot.wim"), manager("bootmgr");
		std::uint64_t imageState = 0, managerState = 0;
		bool foundImage = false, foundManager = false;
		// Both names start with B/b and occupy at most 16 bytes, including UTF-16.
		// Scan the following block too, so partial matches can finish there.
		bool pending = false;
		while (!bytes.empty()) {
			const auto count = std::min<std::size_t>(bytes.size(), 16);
			if (count == 16) {
				const auto block = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes.data()));
				const auto folded = _mm_or_si128(block, _mm_set1_epi8(0x20));
				const bool candidate = _mm_movemask_epi8(_mm_cmpeq_epi8(folded, _mm_set1_epi8('b'))) != 0;
				const bool scan = pending || candidate;
				pending = candidate;
				if (!scan) {
					// Only a leading UTF-16BE zero can carry into the next block.
					imageState = managerState = 0;
					image.advance(imageState, bytes[15]);
					manager.advance(managerState, bytes[15]);
					bytes.remove_prefix(16);
					continue;
				}
			}
			for (unsigned char byte : bytes.substr(0, count)) {
				foundImage |= image.advance(imageState, byte);
				foundManager |= manager.advance(managerState, byte);
				if (foundImage && foundManager) {
					return true;
				}
			}
			bytes.remove_prefix(count);
		}
		return false;
	}
} // namespace

namespace iso_detect {
	/**
	 * @brief Recognizes accepted ISO 9660 or UDF volume descriptors.
	 *
	 * Walks the Volume Recognition Sequence (sectors 16-23, 2048-byte spacing)
	 * with pread, so the descriptor's offset is untouched. Accepts an ISO 9660
	 * PVD (type 0x01, "CD001"), which covers UDF-bridge images, or a UDF
	 * "NSR02"/"NSR03" descriptor, which covers pure-UDF images. "CD001" non-PVD
	 * entries, "BEA01" and "TEA01" are skipped; any other identifier rejects the
	 * image immediately.
	 *
	 * - @p fd Open, readable descriptor for the image. Not closed by this
	 *           function.
	 * @return true if an accepted descriptor is found; false on a short read, an
	 *         unrecognized identifier, or no match within 8 sectors.
	 *
	 * @note Acceptance does not validate the full filesystem or imply bootability.
	 */
	bool hasIso9660OrUdfDescriptor(int fd) {
		using namespace iso_layout;

		for (int i = 0; i < kVrsSectors; ++i) {
			std::uint8_t d[kHeaderSize];
			const posix::off_t offset = static_cast<posix::off_t>(kVrsStart + i * kSectorSize);
			if (posix::pread(fd, d, sizeof(d), offset) != static_cast<posix::ssize_t>(sizeof(d))) {
				return false;
			}

			const std::string_view id(reinterpret_cast<const char*>(d) + kIdOffset, kIdLength);
			if (isAcceptedDescriptor(d[0], id)) {
				return true;
			}
			if (!isRecognitionSequenceId(id)) {
				return false;
			}
		}
		return false;
	}

	/**
	 * @brief Probes an ISO image for Windows installation-media signatures.
	 *
	 * Maps up to the first 8 MiB of the file and checks, in order:
	 *  1. a valid volume header at sector 16 (PVD "CD001", or UDF "NSR02"/"NSR03");
	 *  2. a single-pass Shift-And scan for "boot.wim" and "bootmgr[.efi]",
	 *     case-insensitive, in ASCII, UTF-16LE and UTF-16BE.
	 *
	 * The 8 MiB window is a heuristic: images with signatures outside that
	 * window may not be recognized. The scan exits as soon as both signature
	 * groups have matched; the remainder of the mapped window need not be scanned.
	 *
	 * - @p fd       Open, readable descriptor; mapped from offset 0, not closed here.
	 * - @p fileSize Image size in bytes (from fstat); used for the minimum-size
	 *                 guard and to clamp the mapping window.
	 * @return true if the header is valid and both signature groups are present.
	 *
	 * @note Read-only; the file is not modified. Matching signatures do not
	 *       establish the Windows version or bootability.
	 */
	bool hasWindowsInstallSignatures(int fd, posix::off_t fileSize) {
		constexpr posix::off_t       kMinFileSize = 0x9000;
		constexpr std::size_t kMaxWindow   = 8 * 1024 * 1024;
		constexpr std::size_t kEagerBytes  = 4 * 1024 * 1024;

		if (fileSize < kMinFileSize) {
			return false;
		}

		const auto length = std::min(static_cast<std::size_t>(fileSize), kMaxWindow);
		auto* addr = posix::mmap(nullptr, length, posix::kPROT_READ, posix::kMAP_PRIVATE, fd, 0);
		if (addr == posix::mapFailed()) {
			return false;
		}
		const auto unmap = [length](void* data) { posix::munmap(data, length); };
		std::unique_ptr<void, decltype(unmap)> mapping(addr, unmap);

		posix::madvise(addr, std::min(kEagerBytes, length), posix::kMADV_WILLNEED);
		posix::madvise(addr, length, posix::kMADV_SEQUENTIAL);
		const auto* data = static_cast<const char*>(addr);
		return iso_layout::hasValidVolumeHeader(data, length) && hasWindowsFiles({data, length});
	}
} // namespace iso_detect
