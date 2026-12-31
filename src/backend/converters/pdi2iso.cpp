// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file pdi2iso.cpp
 * @brief PDI sector detection and ISO payload extraction.
 */
// Modified for ISO Commander; modified version dated 2026-12-01.
// Copyright (C) 2005 Salvatore Santagati (PDI2ISO 0.1).
// Original GPL-2.0-or-later code ported under GPL-3.0-or-later.
// Native ISO-only port; CUE generation omitted. See LICENSE for warranty terms.

module isocmd.backend.converters.api;

import std;
import isocmd.backend.converters.decoding.sessions;
import isocmd.backend.converters.decoding.legacySector;

namespace {
	using namespace isocmd_legacy_sector;

	constexpr std::uint64_t legacyPdiHeader = 304;

	/**
	 * @brief InstantCopy image header signature.
	 */
	constexpr std::string_view legacyPdiMagic("TTAFMPVOBCDIMG\x01\x00", 16);

	/**
	 * @brief InstantCopy raw data sector signature.
	 */
	constexpr std::string_view legacyPdiRaw("\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00\x00\x02\x00\x01", 16);

	/**
	 * @brief Validates the PDI header and selects the original cooked or Mode 1 layout.
	 */
	std::optional<LegacySectorLayout> detectPdiLayout(std::ifstream& input) {
		const auto bytes = legacyLength(input);
		if (legacyMatches(input, 32768, std::string_view("\x01" "CD001\x01\x00", 8))) {
			return {};
		}
		if (!legacyMatches(input, 0, legacyPdiMagic)) {
			return {};
		}
		if (legacyMatches(input, legacyPdiHeader, legacyPdiRaw)) {
			return legacyLayout(input, bytes, 0, 2352, legacyPdiHeader);
		}
		// Other raw sync patterns (including upstream's RAW16) are not cooked data.
		if (legacyMatches(input, legacyPdiHeader, legacySync)) {
			return {};
		}
		return legacyLayout(input, bytes, 0, legacyPayload, legacyPdiHeader);
	}
} // namespace

/**
 * @brief Estimates the extracted ISO size of a PDI image, or zero on rejection.
 */
std::size_t estimatePdiIsoBytes(const std::string& path) { return isocmd_legacy_sector::legacyEstimate(path, detectPdiLayout); }

/**
 * @brief Converts a supported Pinnacle InstantCopy data image into ISO.
 */
bool convertPdiToIso(const std::string& path, const std::string& destination,
	std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
	return isocmd_legacy_sector::legacyConvert(path, destination, detectPdiLayout, completed, cancelled) &&
		isocmd_sessions::Image::finishExtraction(destination, cancelled);
}
