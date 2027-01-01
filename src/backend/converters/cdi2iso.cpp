// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cdi2iso.cpp
 * @brief DiscJuggler CDI track discovery and ISO payload extraction.
 *
 * Estimation and conversion share detectCdiLayout(). The mkdcdisc audio/data
 * layout needs separate physical and logical offsets. Audio occupies bytes
 * in the source, while ISO directory records refer to absolute disc sectors.
 * The shared extractor preserves those addresses without copying audio.
 *
 * @see isocmd_legacy_sector::LegacySectorLayout
 */
// Modified for ISO Commander; modified version dated 2026-12-01.
// Copyright (C) 2004 Salvatore Santagati (CDI2ISO 0.1).
// Original GPL-2.0-or-later code ported under GPL-3.0-or-later.
// Native ISO-only port; CUE generation omitted. See LICENSE for warranty terms.
/** CDI footer and session-count layout reference: https://github.com/jozip/cdirip/blob/master/cdi.c */

module isocmd.backend.converters.api;

import std;
import isocmd.backend.converters.decoding.legacySector;

namespace {
	using namespace isocmd_legacy_sector;

	/**
	 * @brief Decode four little-endian bytes from a footer or track record.
	 */
	std::uint32_t legacyLe32(const unsigned char* bytes) {
		std::uint32_t value = 0;
		for (unsigned i = 0; i < 4; ++i) {
			value |= std::uint32_t(bytes[i]) << (8 * i);
		}
		return value;
	}

	/** @brief Exclusive byte limit for the single-track probe and its source. */
	struct CdiDataRange {
		std::uint64_t end;
		bool hasFooter;
	};

	/**
	 * @brief Locate the single-session, single-track header before the eight-byte footer.
	 *
	 * Tags 0x80000004 and 0x80000005 store absolute offsets. Tag 0x80000006 counts back
	 * from EOF. A recognized footer must point to a matching session header.
	 * @return The header offset on success, the file length with hasFooter
	 * false for an unknown version, or no range on a bad read or invalid header.
	 */
	std::optional<CdiDataRange> cdiDataEnd(std::ifstream& input, std::uint64_t bytes) {
		if (bytes < 8) {
			return {};
		}
		std::array<unsigned char, 8> footer{};
		input.seekg(static_cast<std::streamoff>(bytes - footer.size()));
		if (!input.read(reinterpret_cast<char*>(footer.data()), footer.size())) {
			return {};
		}
		const auto version = legacyLe32(footer.data());
		if (version < 0x80000004 || version > 0x80000006) {
			return CdiDataRange{bytes, false};
		}
		const auto offset = legacyLe32(footer.data() + 4);
		if (!offset || offset > bytes) {
			return {};
		}
		const auto end = version == 0x80000006 ? bytes - offset : offset;
		if (end > bytes - 8 || bytes - 8 - end < 4) {
			return {};
		}
		if (!legacyMatches(input, end, std::string_view("\x01\x00\x01\x00", 4))) {
			return {};
		}
		return CdiDataRange{end, true};
	}

	/**
	 * @brief Read the CDI v3.5 metadata for a possible mkdcdisc audio/data image.
	 *
	 * The end-relative size includes the footer. Check the 320–65536 byte
	 * range before allocating, then require two sessions and one track in
	 * the first session. Track records still need independent validation.
	 * @return The complete metadata including the footer, or no candidate.
	 */
	std::optional<std::vector<unsigned char>> readCdiAudioDataMetadata(std::ifstream& input, std::uint64_t bytes) {
		if (bytes < 8) return {};
		std::array<unsigned char, 8> footer{};
		input.clear();
		input.seekg(static_cast<std::streamoff>(bytes - 8));
		if (!input.read(reinterpret_cast<char*>(footer.data()), 8) || legacyLe32(footer.data()) != 0x80000006) return {};
		const auto size = legacyLe32(footer.data() + 4);
		if (size < 320 || size > 65536 || size > bytes) return {};
		const auto end = bytes - size;
		std::vector<unsigned char> metadata(size);
		input.seekg(static_cast<std::streamoff>(end));
		if (!input.read(reinterpret_cast<char*>(metadata.data()), size) || metadata[0] != 2 || metadata[1] != 0 || metadata[2] != 1 || metadata[3] != 0) return {};
		return metadata;
	}

	/**
	 * @brief Locate the second track record relative to the metadata start.
	 *
	 * The first marker must start at byte 8. The second must leave room
	 * for the 157-byte record prefix before the footer.
	 * @return Byte offset of the second marker, or no offset on mismatch.
	 */
	std::optional<std::size_t> findCdiDataTrack(const std::vector<unsigned char>& metadata) {
		constexpr std::string_view marker("\x00\x00\x01\x00\x00\x00\xff\xff\xff\xff\x00\x00\x01\x00\x00\x00\xff\xff\xff\xff", 20);
		const std::string_view view(reinterpret_cast<const char*>(metadata.data()), metadata.size());
		const auto first = view.find(marker);
		if (first != 8) return {};
		const auto second = view.find(marker, first + marker.size());
		if (second == view.npos || second + 157 > metadata.size() - 8) return {};
		return second;
	}

	/**
	 * @brief Physical track lengths and the logical origin of the data session.
	 *
	 * @c count excludes the pregap but may include padding beyond the ISO.
	 * @c lba is the absolute address of the first data sector. @c audioSectors
	 * counts the preceding 2352-byte audio sectors.
	 */
	struct CdiAudioDataFields {
		std::uint32_t count, lba, audioSectors;
	};

	/**
	 * @brief Cross-check the audio and Mode 2 records before using their lengths.
	 *
	 * @pre @p second is the offset returned by findCdiDataTrack() for @p metadata.
	 *
	 * The data LBA must equal the audio length plus 11250 sectors. Both
	 * recorded data totals must include the same 150-sector pregap.
	 * @return Geometry for the supported record pair, or no value on mismatch.
	 */
	std::optional<CdiAudioDataFields> readCdiTrackFields(const std::vector<unsigned char>& metadata, std::size_t second) {
		const auto field = [&](std::size_t offset) { return legacyLe32(metadata.data() + second + offset); };
		const auto count = field(94), lba = field(120);
		const auto audioSectors = legacyLe32(metadata.data() + 8 + 124);
		if (second < 8 + 157 || legacyLe32(metadata.data() + 8 + 104) != 0 ||
			std::uint64_t(audioSectors) + 11250 != lba) return {};
		if (field(104) != 2 || field(148) != 4 || count < 19 || lba < 64 || field(124) != std::uint64_t(count) + 150 || field(153) != field(124)) return {};
		return CdiAudioDataFields{count, lba, audioSectors};
	}

	/**
	 * @brief Reconcile physical track boundaries with the ISO volume size.
	 *
	 * @param input Seekable CDI stream used to probe the volume descriptors.
	 * @param end Byte offset of the metadata immediately after the data track.
	 * @param fields Track lengths and absolute data LBA from readCdiTrackFields().
	 * @return A layout limited to the declared volume, or no layout if the
	 * tracks do not fit exactly, the output size overflows or the volume is invalid.
	 *
	 * The 150 pregap sectors use the data stride of 2336 bytes. Each payload
	 * starts after an eight-byte subheader. Keep the LBA as an output prefix
	 * so the physical pregap and any trailing padding stay out of the copy.
	 */
	std::optional<LegacySectorLayout> cdiAudioDataLayout(std::ifstream& input, std::uint64_t end, CdiAudioDataFields fields) {
		const auto [count, lba, audioSectors] = fields;
		const auto trackBytes = std::uint64_t(count) * 2336;
		if (trackBytes > end || end - trackBytes != std::uint64_t(audioSectors) * 2352 + 150 * 2336 || std::uint64_t(lba) + count > std::numeric_limits<std::uint32_t>::max() || std::uint64_t(lba) + count > std::numeric_limits<std::size_t>::max() / legacyPayload) return {};
		LegacySectorLayout layout{0, count, 2336, 8, end - trackBytes, lba, 0};
		const auto volume = legacyVolumeSectors(input, layout, true);
		if (!volume || *volume > count) return {};
		layout.count = *volume;
		return layout;
	}

	/**
	 * @brief Check the descriptor sequence to copy into the logical prefix.
	 *
	 * Scan track sectors 16 through 63 at most. Require a primary descriptor
	 * with 2048-byte blocks and an absolute root extent inside the data volume.
	 * @return The layout with descriptorCount including the terminator, or no
	 * layout if the sequence is incomplete, unreadable or unsupported.
	 */
	std::optional<LegacySectorLayout> validateCdiDescriptors(std::ifstream& input, LegacySectorLayout layout) {
		std::array<unsigned char, 2048> descriptor{};
		bool primary = false;
		for (std::uint64_t i = 16; i < std::min<std::uint64_t>(64, layout.count); ++i) {
			input.clear();
			input.seekg(static_cast<std::streamoff>(layout.base + i * 2336 + 8));
			if (!input.read(reinterpret_cast<char*>(descriptor.data()), descriptor.size()) || std::string_view(reinterpret_cast<char*>(descriptor.data()+1), 6) != "CD001\x01") return {};
			if (descriptor[0] == 1) {
				const auto root = legacyBothEndian(descriptor.data()+158, 4);
				if (!root || *root < layout.logicalPrefix || *root >= layout.logicalPrefix + layout.count || legacyBothEndian(descriptor.data()+128, 2) != 2048) return {};
				primary = true;
			}
			if (descriptor[0] == 255) {
				layout.descriptorCount = i - 15;
				return primary ? std::optional{layout} : std::nullopt;
			}
			if (descriptor[0] > 3) return {};
		}
		return {};
	}

	/**
	 * @brief Probe the two-session layout before trying single-track detection.
	 *
	 * Metadata, track geometry and ISO descriptors must agree. Extraction
	 * checks individual Mode 2 subheaders as it reads the selected volume.
	 */
	std::optional<LegacySectorLayout> detectCdiAudioData(std::ifstream& input, std::uint64_t bytes) {
		const auto metadata = readCdiAudioDataMetadata(input, bytes);
		if (!metadata) return {};
		const auto second = findCdiDataTrack(*metadata);
		if (!second) return {};
		const auto fields = readCdiTrackFields(*metadata, *second);
		if (!fields) return {};
		const auto layout = cdiAudioDataLayout(input, bytes - metadata->size(), *fields);
		if (!layout) return {};
		return validateCdiDescriptors(input, *layout);
	}

	/**
	 * @brief Select the CDI layout used by both estimation and extraction.
	 *
	 * After the audio/data probe, clear stream errors before testing a
	 * single track with a 150-sector pregap. A leading sync pattern selects
	 * raw probing. Otherwise try cooked sectors. An unknown footer requires
	 * a primary ISO descriptor to bound the copy.
	 */
	std::optional<LegacySectorLayout> detectCdiLayout(std::ifstream& input) {
		const auto length = legacyLength(input);
		if (auto layout = detectCdiAudioData(input, length)) return layout;
		input.clear();
		const auto bytes = cdiDataEnd(input, length);
		if (!bytes) {
			return {};
		}
		if (!legacyMatches(input, 0, legacySync)) {
			return legacyLayout(input, bytes->end, legacyPregap, 2048, 0, !bytes->hasFooter);
		}
		for (const auto stride : {2352u, 2368u, 2448u}) {
			if (legacyMatches(input, stride, legacySync)) {
				if (auto layout = legacyLayout(input, bytes->end, legacyPregap, stride, 0, !bytes->hasFooter)) {
					return layout;
				}
			}
		}
		return {};
	}
} // namespace

std::size_t estimateCdiIsoBytes(const std::string& path) { return isocmd_legacy_sector::legacyEstimate(path, detectCdiLayout); }

bool convertCdiToIso(const std::string& path, const std::string& destination,
	std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
	return isocmd_legacy_sector::legacyConvert(path, destination, detectCdiLayout, completed, cancelled);
}
