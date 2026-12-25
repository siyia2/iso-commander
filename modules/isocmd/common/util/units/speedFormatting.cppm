// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file speedFormatting.cppm
 * @brief Shared transfer speed formatting.
 */

export module isocmd.common.util.units.speedFormatting;

import std;

/**
 * @brief Converts MiB/s to decimal kB/s, MB/s or GB/s with one decimal place.
 */
export std::string formatSpeed(double mibPerSec);
