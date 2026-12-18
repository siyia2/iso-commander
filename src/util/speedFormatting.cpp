// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file speedFormatting.cpp
 * @brief Shared transfer speed formatting.
 */

module isocmd.util.speedFormatting;

import std;

/**
 * @brief Formats a transfer speed as a human-readable string.
 *
 * Returns KB/s below 0.1 MB/s, GB/s above 999 MB/s, and MB/s
 * otherwise, using binary scaling and one decimal place.
 *
 * @param mbPerSec Transfer speed in mebibytes per second (displayed as MB/s).
 * @return Formatted string such as @c "45.3 MB/s" or @c "98.4 KB/s".
 */
std::string formatSpeed(double mbPerSec) {

	std::ostringstream oss;
	oss << std::fixed << std::setprecision(1);
	if (mbPerSec < 0.1) {
		oss << (mbPerSec * 1024) << " KB/s";
	} else if (mbPerSec > 999.0) {
		oss << (mbPerSec / 1024) << " GB/s";
	} else {
		oss << mbPerSec << " MB/s";
	}
	return oss.str();

}
