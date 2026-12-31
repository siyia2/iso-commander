// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cdi2iso.cpp
 * @brief DiscJuggler CDI track discovery and ISO payload extraction.
 */
// Modified for ISO Commander; modified version dated 2026-12-01.
// Copyright (C) 2004 Salvatore Santagati (CDI2ISO 0.1).
// Original GPL-2.0-or-later code ported under GPL-3.0-or-later.
// Native ISO-only port; CUE generation omitted. See LICENSE for warranty terms.
/** CDI footer and session-count layout reference: https://github.com/jozip/cdirip/blob/master/cdi.c */

module isocmd.backend.converters.api;

import std;
import isocmd.backend.converters.decoding.sessions;
import isocmd.backend.converters.decoding.legacySector;
import isocmd.backend.infra.cancellation;

namespace {
	using namespace isocmd_legacy_sector;



	/**
	 * @brief Decodes a little-endian 32-bit CDI footer field.
	 */
	std::uint32_t legacyLe32(const unsigned char* bytes) {
		std::uint32_t value = 0;
		for (unsigned i = 0; i < 4; ++i) {
			value |= std::uint32_t(bytes[i]) << (8 * i);
		}
		return value;
	}

	/** @brief Track the end of image data and whether a CDI footer was found. */
	struct CdiDataRange {
		std::uint64_t end;
		bool hasFooter;
	};

	/**
	 * @brief Locates known CDI track boundaries; unknown footers require volume-bounded extraction.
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
	 * @brief Selects CDI2ISO's cooked or raw sector layout with its 150-sector pregap.
	 */
	std::optional<LegacySectorLayout> detectCdiLayout(std::ifstream& input) {
		const auto bytes = cdiDataEnd(input, legacyLength(input));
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

namespace cdi_multisession {
	using namespace isocmd_legacy_sector;



	/**
	 * @brief Decodes a little-endian 32-bit CDI footer field.
	 */
	std::uint32_t legacyLe32(const unsigned char* bytes) {
		std::uint32_t value = 0;
		for (unsigned i = 0; i < 4; ++i) {
			value |= std::uint32_t(bytes[i]) << (8 * i);
		}
		return value;
	}

	/** @brief Track the end of image data and whether a CDI footer was found. */
	struct CdiDataRange {
		std::uint64_t end;
		bool hasFooter;
		unsigned sessions = 1;
		bool multiple = false;
	};

	/** @brief Check session and initial track counts before selecting the parser. */
	std::optional<CdiDataRange> cdiCounts(std::ifstream& input, std::uint64_t end, std::uint32_t version) {
		std::array<unsigned char, 4> header{};
		input.seekg(static_cast<std::streamoff>(end));
		if (!input.read(reinterpret_cast<char*>(header.data()), header.size()) ||
			!header[0] || header[0] > 99 || header[1] || !header[2] || header[2] > 99 || header[3] ||
			((header[0] > 1 || header[2] > 1) && version != 0x80000006)) {
			return {};
		}
		return CdiDataRange{end, true, header[0], header[0] > 1 || header[2] > 1};
	}

	/**
	 * @brief Locates known CDI track boundaries; unknown footers require volume-bounded extraction.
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
		return cdiCounts(input, end, version);
	}

	/** @brief Fixed fields after the variable-length track name. */
	using CdiFields = std::array<unsigned char, 0xe4 + 8 - 0x30>;

	/** @brief Require two indices and no CD-Text in each track. */
	bool cdiFields(std::ifstream& input, CdiFields& fields) {
		std::array<unsigned char, 0x11> header{};
		if (!input.read(reinterpret_cast<char*>(header.data()), header.size()) ||
			header[0] != 0xff || header[1] != 0xff) {
			return false;
		}
		input.seekg(header.back() + 0x30 - 0x11, std::ios::cur);
		if (!input.read(reinterpret_cast<char*>(fields.data()), fields.size()) ||
			fields[0] != 2 || fields[1] || legacyLe32(fields.data() + 10)) {
			return false;
		}
		return true;
	}

	/** @brief Read one CDI 3.5 track with two indices and no per-track CD-Text.
	 * @see https://psx-spx.consoledev.net/cdromfileformats/#cdrom-disk-images-cdi-discjuggler
	 */
	bool cdiTrack(std::ifstream& input, std::uint64_t end, unsigned session, unsigned number, bool more,
		std::uint64_t& base, isocmd_sessions::Image& image) {
		CdiFields fields{};
		if (!cdiFields(input, fields)) {
			return false;
		}
		const auto gap = legacyLe32(fields.data() + 2);
		const auto count = legacyLe32(fields.data() + 6);
		const auto* info = fields.data() + 14;
		const auto encoding = legacyLe32(info + 0x2a);
		if (legacyLe32(info + 10) != session || legacyLe32(info + 14) != number ||
			info[0xa8] != more || encoding > 4) {
			return false;
		}
		constexpr std::size_t strides[]{2048, 2336, 2352, 2368, 2448};
		const auto stride = strides[encoding];
		const auto total = std::uint64_t(gap) + count;
		if (total != legacyLe32(info + 22) || total != legacyLe32(info + 51) ||
			total > (end - base) / stride) {
			return false;
		}
		const auto start = base + std::uint64_t(gap) * stride;
		base += total * stride;
		return image.add(start, count, legacyLe32(info + 18), stride, info[2], end);
	}

	/** @brief Bound the CDI 3.5 disc descriptor and its variable name before the footer. */
	bool completeDiscDescriptor(std::ifstream& input, std::uint64_t footer) {
		constexpr std::uint64_t fixedBytes = 0x5f + 4 - 8;
		const auto start = static_cast<std::uint64_t>(input.tellg());
		std::array<unsigned char, 0x11> prefix{};
		return start <= footer && footer - start >= fixedBytes &&
			input.read(reinterpret_cast<char*>(prefix.data()), prefix.size()) &&
			prefix[0] == 0xff && prefix[1] == 0xff && prefix.back() <= footer - start - fixedBytes;
	}

	/** @brief Check the entire session table and physical payload before extraction. */
	bool cdiSessions(std::ifstream& input, CdiDataRange data, isocmd_sessions::Image& image) {
		const auto length = legacyLength(input);
		if (length < 8) {
			return false;
		}
		input.seekg(static_cast<std::streamoff>(data.end + 1));
		std::uint64_t base = 0;
		unsigned number = 0;
		std::vector<unsigned> sessionStarts;
		for (unsigned i = 0; i < data.sessions; ++i) {
			std::array<unsigned char, 15> header{};
			if (!input.read(reinterpret_cast<char*>(header.data()), header.size()) ||
				header[0] || !header[1] || header[1] > 99 - number || header[2]) {
				return false;
			}
			sessionStarts.push_back(number);
			for (unsigned j = 0; j < header[1]; ++j) {
				if (!cdiTrack(input, data.end, i, number++, j + 1 < header[1], base, image)) {
					return false;
				}
			}
		}
		std::array<char, 15> last{};
		return base == data.end && input.read(last.data(), last.size()) &&
			!last[0] && !last[1] && completeDiscDescriptor(input, length - 8) &&
			image.validate(input, sessionStarts);
	}

	bool declaresMultipleSessions(std::ifstream& input) {
		const auto data = cdiDataEnd(input, legacyLength(input));
		return data && data->sessions > 1;
	}

	bool detect(std::ifstream& input, isocmd_sessions::Image& image) {
		const auto data = cdiDataEnd(input, legacyLength(input));
		return data && data->sessions > 1 && cdiSessions(input, *data, image);
	}
} // namespace cdi_multisession


/**
 * @brief Estimates the extracted ISO size of a CDI image, or zero on rejection.
 */
std::size_t estimateCdiIsoBytes(const std::string& path) { std::ifstream input(path, std::ios::binary);
	if (!input) return 0;
	const bool multiple = cdi_multisession::declaresMultipleSessions(input);
	input.clear();
	if (!multiple) {
		const auto layout = detectCdiLayout(input);
		return layout ? layout->outputBytes() : 0;
	}
	isocmd_sessions::Image image;
	return cdi_multisession::detect(input, image) ? image.bytes() : 0; }

/**
 * @brief Converts a supported DiscJuggler data image into ISO.
 */
bool convertCdiToIso(const std::string& path, const std::string& destination,
	std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
	std::ifstream input(path, std::ios::binary);
	if (!input || GlobalState::observeCancellation(cancelled)) return false;
	const bool multiple = cdi_multisession::declaresMultipleSessions(input);
	input.clear();
	if (!multiple) {
		input.close();
		return isocmd_legacy_sector::legacyConvert(path, destination, detectCdiLayout, completed, cancelled);
	}
	input.clear();
	isocmd_sessions::Image image(cancelled);
	std::error_code ec;
	if (std::filesystem::equivalent(path, destination, ec) || !cdi_multisession::detect(input, image) ||
		GlobalState::observeCancellation(cancelled)) return false;
	std::ofstream output(destination, std::ios::binary | std::ios::trunc);
	if (!output) return false;
	const bool ok = image.copy(input, output, completed, cancelled);
	output.close();
	if (ok && output && !GlobalState::observeCancellation(cancelled)) return true;
	std::filesystem::remove(destination, ec);
	return false;
}
