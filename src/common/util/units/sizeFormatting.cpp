// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file sizeFormatting.cpp
 * @brief Shared binary size formatting.
 */

module isocmd.common.util.units.sizeFormatting;

import std;

/**
 * @brief Formats a byte count using automatically scaled IEC units.
 * @param bytes Size in bytes.
 * @return Formatted size with two decimal places and a spaced IEC unit suffix.
 */
std::string formatFileSize(double bytes) {
	constexpr const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
	std::size_t unit = 0;
	while (bytes >= 1024 && unit < 6) {
		bytes /= 1024;
		++unit;
	}
	std::ostringstream oss;
	oss << std::fixed << std::setprecision(2) << bytes << " " << units[unit];
	return oss.str();
}

/**
 * @brief Formats database capacity using spaced binary units.
 * @param bytes Database size in bytes.
 * @return Exact bytes below 1024 bytes or rounded KiB otherwise,
 *         with a space before the unit and no decimal places.
 */
std::string formatDatabaseSize(std::uintmax_t bytes) {
	if (bytes < 1024) {
		return std::to_string(bytes) + " B";
	}
	std::ostringstream oss;
	oss << std::fixed << std::setprecision(0) << bytes / 1024.0 << " KiB";
	return oss.str();
}
