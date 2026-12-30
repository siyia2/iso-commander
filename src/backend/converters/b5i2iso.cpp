// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file b5i2iso.cpp
 * @brief B5I and BWI sector layout detection and ISO payload extraction.
 */
// Modified for ISO Commander; modified version dated 2026-12-01.
// Copyright (C) 2004,2005 Salvatore Santagati (B5I2ISO 0.2).
// Original GPL-2.0-or-later code ported under GPL-3.0-or-later.
// Native ISO-only port; CUE generation omitted. See LICENSE for warranty terms.

module isocmd.backend.converters.api;

import std;
import isocmd.backend.converters.shared.descriptors;
import isocmd.backend.converters.decoding.sessions;
import isocmd.backend.converters.decoding.legacySector;

namespace {
	using namespace isocmd_legacy_sector;

	/**
	 * @brief BlindWrite B5I data marker.
	 */
	constexpr std::string_view legacyB5Marker("\0\0\0\0\0\0\0\0\0\0\0\x90\0\x48\0\xd8", 16);

	/**
	 * @brief BlindWrite BWI data marker.
	 */
	constexpr std::string_view legacyBwiMarker("\0\0\0\0\0\0\0\0\0\0\0\x90\0\xc1\0\x12", 16);

	/**
	 * @brief B5I sector header signature.
	 */
	constexpr std::string_view legacyB5Sync("\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00\x00\x00\x01\x01", 16);

	/**
	 * @brief BWI sector header signature.
	 */
	constexpr std::string_view legacyBwiSync("\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00\x00\x02\x01\x01", 16);

	/**
	 * @brief BlindWrite subchannel signature.
	 */
	constexpr std::string_view legacySubSync("\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x41\x01\x00\x00", 16);

	/**
	 * @brief Implements B5I2ISO's BlindWrite markers, lead-in and raw sector selection.
	 */
	std::optional<LegacySectorLayout> detectB5iLayout(std::ifstream& input) {
		const auto bytes = legacyLength(input);
		if (legacyMatches(input, 32768, std::string_view("\x01" "CD001\x01\x00", 8))) {
			return {};
		}
		const bool b5i = legacyMatches(input, 2336, legacyB5Marker);
		if (!b5i && !legacyMatches(input, 2336, legacyBwiMarker)) {
			return {};
		}
		const auto skip = b5i ? legacyPregap : 0;
		if (legacyMatches(input, 2352, legacySubSync)) {
			return legacyLayout(input, bytes, skip, 2448);
		}
		if (legacyMatches(input, 2352, legacyB5Sync) || legacyMatches(input, 2352, legacyBwiSync)) {
			return legacyLayout(input, bytes, skip, 2352);
		}
		return {};
	}
} // namespace

/**
 * @brief Estimates the extracted ISO size of a B5I/BWI image, or zero on rejection.
 */
std::size_t estimateB5iIsoBytes(const std::string& path) {
	if (const auto size = isocmd_descriptors::estimate(path)) {
		return *size;
	}
	return isocmd_legacy_sector::legacyEstimate(path, detectB5iLayout);
}

/**
 * @brief Converts a supported BlindWrite raw data image into ISO.
 */
bool convertB5iToIso(const std::string& path, const std::string& destination,
	std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
	if (const auto result = isocmd_descriptors::convert(path, destination, completed, cancelled)) {
		return *result;
	}
	return isocmd_legacy_sector::legacyConvert(path, destination, detectB5iLayout, completed, cancelled,
		isocmd_sessions::Image::finishFlat);
}
