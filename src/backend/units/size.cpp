// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file size.cpp
 * @brief Shared binary size formatting.
 */

module isocmd.backend.units.size;

import std;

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

std::string formatDatabaseSize(std::uintmax_t bytes) {
	if (bytes < 1024) {
		return std::to_string(bytes) + " B";
	}
	std::ostringstream oss;
	oss << std::fixed << std::setprecision(0) << bytes / 1024.0 << " KiB";
	return oss.str();
}
