// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file speedFormatting.cpp
 * @brief Shared transfer speed formatting.
 */

module isocmd.common.util.units.speedFormatting;

import std;

/**
 * @brief Formats a transfer speed as a human-readable string.
 *
 * Returns kB/s below 0.1 MB/s, GB/s above 999 MB/s, and MB/s
 * otherwise, using decimal scaling and one decimal place.
 *
 * @param mibPerSec Transfer speed in mebibytes per second.
 * @return Formatted string such as @c "45.3 MB/s" or @c "98.4 kB/s".
 */
std::string formatSpeed(double mibPerSec) {
	const double mbPerSec = mibPerSec * (1048576.0 / 1000000.0);

	std::ostringstream oss;
	oss << std::fixed << std::setprecision(1);
	if (mibPerSec < 0.1 * (1000000.0 / 1048576.0)) {
		oss << (mbPerSec * 1000) << " kB/s";
	} else if (mibPerSec > 999.0 * (1000000.0 / 1048576.0)) {
		oss << (mbPerSec / 1000) << " GB/s";
	} else {
		oss << mbPerSec << " MB/s";
	}
	return oss.str();
}
