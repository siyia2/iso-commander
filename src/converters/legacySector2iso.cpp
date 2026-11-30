// SPDX-License-Identifier: GPL-2.0-or-later
// Modified for ISO Commander; modified version dated 2026-11-30.
// Copyright (C) 2004,2005 Salvatore Santagati (B5I2ISO 0.2).
// Copyright (C) 2004 Salvatore Santagati (CDI2ISO 0.1).
// Copyright (C) 2005 Salvatore Santagati (PDI2ISO 0.1).
// Native ISO-only ports of the original sector extraction algorithms.
// CUE generation is intentionally omitted. See LICENSE for warranty terms.
// CDI footer and session-count layout reference: https://github.com/jozip/cdirip/blob/master/cdi.c

import std;
import isocmd.ops.convert;
import isocmd.core.cancellation;

namespace {

constexpr std::size_t legacyPayload = 2048;
constexpr std::uint64_t legacyPregap = 150;
constexpr std::uint64_t legacyPdiHeader = 304;
constexpr std::string_view legacyPdiMagic("TTAFMPVOBCDIMG\x01\x00", 16);
constexpr std::string_view legacyPdiRaw("\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00\x00\x02\x00\x01", 16);
constexpr std::string_view legacySync("\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00", 12);
constexpr std::string_view legacyB5Marker("\0\0\0\0\0\0\0\0\0\0\0\x90\0\x48\0\xd8", 16);
constexpr std::string_view legacyBwiMarker("\0\0\0\0\0\0\0\0\0\0\0\x90\0\xc1\0\x12", 16);
constexpr std::string_view legacyB5Sync("\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00\x00\x00\x01\x01", 16);
constexpr std::string_view legacyBwiSync("\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00\x00\x02\x01\x01", 16);
constexpr std::string_view legacySubSync("\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x41\x01\x00\x00", 16);

/** @brief Validated input geometry and number of output sectors. */
struct LegacySectorLayout {
	std::uint64_t skip, count;
	std::size_t stride, offset;
	std::uint64_t base = 0; ///< Byte offset before the first physical sector.
	std::uint64_t outputBytes() const { return count * legacyPayload; }
};

/** @brief Reads an exact signature at a fixed byte offset without retaining stream errors. */
bool legacyMatches(std::ifstream& input, std::uint64_t position, std::string_view signature) {
	std::array<char, 16> bytes{};
	if (signature.size() > bytes.size()) return false;
	input.clear();
	input.seekg(static_cast<std::streamoff>(position));
	return input.read(bytes.data(), static_cast<std::streamsize>(signature.size())) &&
	       std::string_view(bytes.data(), signature.size()) == signature;
}

/** @brief Reads the length of an opened input stream. */
std::uint64_t legacyLength(std::ifstream& input) {
	input.seekg(0, std::ios::end);
	const auto end = input.tellg();
	return end > 0 ? static_cast<std::uint64_t>(end) : 0;
}

/** @brief Reads an ISO 9660 both-endian integer and rejects inconsistent copies. */
std::optional<std::uint32_t> legacyBothEndian(const unsigned char* bytes, unsigned width) {
	std::uint32_t little = 0, big = 0;
	for (unsigned i = 0; i < width; ++i) {
		little |= std::uint32_t(bytes[i]) << (8 * i);
		big = (big << 8) | bytes[width + i];
	}
	if (little != big) return {};
	return little;
}

/** @brief Finds the first ISO 9660 descriptor or recognizes UDF in logical sectors 16–63. */
std::optional<std::uint64_t> legacyDescriptorStart(std::ifstream& input, const LegacySectorLayout& layout,
                                                   bool& udf) {
	for (std::uint64_t i = 16; i < std::min<std::uint64_t>(layout.count, 64); ++i) {
		const auto pos = layout.base + (layout.skip + i) * layout.stride + layout.offset + 1;
		if (legacyMatches(input, pos, "CD001\x01")) return i;
		if (legacyMatches(input, pos, "NSR02\x01") || legacyMatches(input, pos, "NSR03\x01")) udf = true;
	}
	return {};
}

/** @brief Validates both-endian primary-volume fields and converts the size to payload sectors. */
std::optional<std::uint64_t> legacyPrimaryVolumeSectors(const std::array<unsigned char, 132>& descriptor,
                                                       std::uint64_t sector, std::uint64_t count) {
	const auto blocks = legacyBothEndian(descriptor.data() + 80, 4);
	const auto blockSize = legacyBothEndian(descriptor.data() + 128, 2);
	if (!blocks || !blockSize || (*blockSize != 512 && *blockSize != 1024 && *blockSize != 2048)) return {};
	const auto sectors = (std::uint64_t(*blocks) * *blockSize + legacyPayload - 1) / legacyPayload;
	if (sectors <= sector || sectors > count) return {};
	return sectors;
}

/** @brief Validates the primary ISO volume, or recognizes UDF when the track end is known. */
std::optional<std::uint64_t> legacyVolumeSectors(std::ifstream& input, const LegacySectorLayout& layout,
                                                bool boundToVolume) {
	bool udf = false;
	const auto start = legacyDescriptorStart(input, layout, udf);
	// UDF recognition alone cannot establish the end of a footerless CDI track.
	if (!start) {
		if (udf && !boundToVolume) return layout.count;
		return {};
	}
	std::array<unsigned char, 132> descriptor{};
	for (std::uint64_t i = *start; i < layout.count; ++i) {
		input.clear();
		input.seekg(static_cast<std::streamoff>(layout.base + (layout.skip + i) * layout.stride + layout.offset));
		if (!input.read(reinterpret_cast<char*>(descriptor.data()), descriptor.size())) return {};
		if (std::string_view(reinterpret_cast<const char*>(descriptor.data() + 1), 6) != "CD001\x01") return {};
		if (descriptor[0] == 1) return legacyPrimaryVolumeSectors(descriptor, i, layout.count);
		if (descriptor[0] > 3) return {};
	}
	return {};
}

/** @brief Validates physical geometry and the declared volume; optionally bounds data with an unknown track end. */
std::optional<LegacySectorLayout> legacyLayout(std::ifstream& input, std::uint64_t bytes,
                                             std::uint64_t skip, std::size_t stride, std::uint64_t base = 0,
                                             bool boundToVolume = false) {
	if (bytes < base) return {};
	const auto sectors = (bytes - base) / stride;
	const std::size_t offset = stride == legacyPayload ? 0 : 16;
	if (sectors <= skip + 16 || (sectors - skip) > std::numeric_limits<std::size_t>::max() / legacyPayload) return {};
	LegacySectorLayout layout{skip, sectors - skip, stride, offset, base};
	const auto volume = legacyVolumeSectors(input, layout, boundToVolume);
	if (!volume) return {};
	if (boundToVolume) layout.count = *volume;
	return layout;
}

/** @brief Implements B5I2ISO's BlindWrite markers, lead-in and raw sector selection. */
std::optional<LegacySectorLayout> detectB5iLayout(std::ifstream& input) {
	const auto bytes = legacyLength(input);
	if (legacyMatches(input, 32768, std::string_view("\x01" "CD001\x01\x00", 8))) return {};
	const bool b5i = legacyMatches(input, 2336, legacyB5Marker);
	if (!b5i && !legacyMatches(input, 2336, legacyBwiMarker)) return {};
	const auto skip = b5i ? legacyPregap : 0;
	if (legacyMatches(input, 2352, legacySubSync)) return legacyLayout(input, bytes, skip, 2448);
	if (legacyMatches(input, 2352, legacyB5Sync) || legacyMatches(input, 2352, legacyBwiSync))
		return legacyLayout(input, bytes, skip, 2352);
	return {};
}

/** @brief Decodes a little-endian 32-bit CDI footer field. */
std::uint32_t legacyLe32(const unsigned char* bytes) {
	std::uint32_t value = 0;
	for (unsigned i = 0; i < 4; ++i) value |= std::uint32_t(bytes[i]) << (8 * i);
	return value;
}

struct CdiDataRange {
	std::uint64_t end;
	bool hasFooter;
};

/** @brief Locates known CDI track boundaries; unknown footers require volume-bounded extraction. */
std::optional<CdiDataRange> cdiDataEnd(std::ifstream& input, std::uint64_t bytes) {
	if (bytes < 8) return {};
	std::array<unsigned char, 8> footer{};
	input.seekg(static_cast<std::streamoff>(bytes - footer.size()));
	if (!input.read(reinterpret_cast<char*>(footer.data()), footer.size())) return {};
	const auto version = legacyLe32(footer.data());
	if (version < 0x80000004 || version > 0x80000006) return CdiDataRange{bytes, false};
	const auto offset = legacyLe32(footer.data() + 4);
	if (!offset || offset > bytes) return {};
	const auto end = version == 0x80000006 ? bytes - offset : offset;
	if (end > bytes - 8 || bytes - 8 - end < 4) return {};
	if (!legacyMatches(input, end, std::string_view("\x01\x00\x01\x00", 4))) return {};
	return CdiDataRange{end, true};
}

/** @brief Selects CDI2ISO's cooked or raw sector layout with its 150-sector pregap. */
std::optional<LegacySectorLayout> detectCdiLayout(std::ifstream& input) {
	const auto bytes = cdiDataEnd(input, legacyLength(input));
	if (!bytes) return {};
	if (!legacyMatches(input, 0, legacySync)) return legacyLayout(input, bytes->end, legacyPregap, 2048, 0, !bytes->hasFooter);
	for (const auto stride : {2352u, 2368u, 2448u}) {
		if (legacyMatches(input, stride, legacySync)) {
			if (auto layout = legacyLayout(input, bytes->end, legacyPregap, stride, 0, !bytes->hasFooter)) return layout;
		}
	}
	return {};
}

/** @brief Validates the PDI header and selects the original cooked or Mode 1 layout. */
std::optional<LegacySectorLayout> detectPdiLayout(std::ifstream& input) {
	const auto bytes = legacyLength(input);
	if (legacyMatches(input, 32768, std::string_view("\x01" "CD001\x01\x00", 8))) return {};
	if (!legacyMatches(input, 0, legacyPdiMagic)) return {};
	if (legacyMatches(input, legacyPdiHeader, legacyPdiRaw))
		return legacyLayout(input, bytes, 0, 2352, legacyPdiHeader);
	// Other raw sync patterns (including upstream's RAW16) are not cooked data.
	if (legacyMatches(input, legacyPdiHeader, legacySync)) return {};
	return legacyLayout(input, bytes, 0, legacyPayload, legacyPdiHeader);
}

using LegacyDetector = std::optional<LegacySectorLayout>(*)(std::ifstream&);

/** @brief Shares geometry detection between size estimation and conversion. */
std::size_t legacyEstimate(const std::string& path, LegacyDetector detect) {
	std::ifstream input(path, std::ios::binary);
	if (!input) return 0;
	const auto layout = detect(input);
	return layout ? static_cast<std::size_t>(layout->outputBytes()) : 0;
}

/** @brief Copies only complete Mode 1 payloads, with progress and cooperative cancellation. */
bool legacyCopy(std::ifstream& input, std::ofstream& output, const LegacySectorLayout& layout,
                std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
	std::array<char, 2448> sector{};
	input.clear();
	input.seekg(static_cast<std::streamoff>(layout.base + layout.skip * layout.stride));
	for (std::uint64_t i = 0; i < layout.count; ++i) {
		if (GlobalState::observeCancellation(cancelled)) return false;
		if (!input.read(sector.data(), static_cast<std::streamsize>(layout.stride))) return false;
		if (layout.offset && (std::string_view(sector.data(), 12) != legacySync || sector[15] != 1)) return false;
		if (!output.write(sector.data() + layout.offset, legacyPayload)) return false;
		if (completed) completed->fetch_add(legacyPayload, std::memory_order_relaxed);
	}
	return !GlobalState::observeCancellation(cancelled);
}

/** @brief Runs a legacy sector extraction and removes incomplete output on failure. */
bool legacyConvert(const std::string& path, const std::string& destination, LegacyDetector detect,
                   std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
	if (GlobalState::observeCancellation(cancelled)) return false;
	std::error_code ec;
	if (std::filesystem::equivalent(path, destination, ec)) return false;
	std::ifstream input(path, std::ios::binary);
	if (!input) return false;
	const auto layout = detect(input);
	if (!layout || GlobalState::observeCancellation(cancelled)) return false;
	std::ofstream output(destination, std::ios::binary | std::ios::trunc);
	if (!output) return false;
	const bool ok = legacyCopy(input, output, *layout, completed, cancelled);
	output.close();
	if (ok && output && !GlobalState::observeCancellation(cancelled)) return true;
	std::filesystem::remove(destination, ec);
	return false;
}

} // namespace

/** @brief Estimates the extracted ISO size of a B5I/BWI image, or zero on rejection. */
std::size_t estimateB5iIsoBytes(const std::string& path) { return legacyEstimate(path, detectB5iLayout); }
/** @brief Estimates the extracted ISO size of a CDI image, or zero on rejection. */
std::size_t estimateCdiIsoBytes(const std::string& path) { return legacyEstimate(path, detectCdiLayout); }
/** @brief Converts a supported BlindWrite raw data image into ISO. */
bool convertB5iToIso(const std::string& path, const std::string& destination,
                     std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
	return legacyConvert(path, destination, detectB5iLayout, completed, cancelled);
}
/** @brief Converts a supported DiscJuggler data image into ISO. */
bool convertCdiToIso(const std::string& path, const std::string& destination,
                     std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
	return legacyConvert(path, destination, detectCdiLayout, completed, cancelled);
}

/** @brief Estimates the extracted ISO size of a PDI image, or zero on rejection. */
std::size_t estimatePdiIsoBytes(const std::string& path) { return legacyEstimate(path, detectPdiLayout); }
/** @brief Converts a supported Pinnacle InstantCopy data image into ISO. */
bool convertPdiToIso(const std::string& path, const std::string& destination,
                     std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
	return legacyConvert(path, destination, detectPdiLayout, completed, cancelled);
}
