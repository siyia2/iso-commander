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
import isocmd.backend.converters.decoding.legacySector;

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

/**
 * @brief Estimates the extracted ISO size of a CDI image, or zero on rejection.
 */
std::size_t estimateCdiIsoBytes(const std::string& path) { return isocmd_legacy_sector::legacyEstimate(path, detectCdiLayout); }

/**
 * @brief Converts a supported DiscJuggler data image into ISO.
 */
bool convertCdiToIso(const std::string& path, const std::string& destination,
	std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
	return isocmd_legacy_sector::legacyConvert(path, destination, detectCdiLayout, completed, cancelled);
}
