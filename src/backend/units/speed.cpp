// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file speed.cpp
 * @brief Shared transfer speed formatting.
 */

module isocmd.backend.units.speed;

import std;

/** @brief Select units using unrounded values to avoid changing units at display rounding boundaries. */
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
