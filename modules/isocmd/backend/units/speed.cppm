// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file speed.cppm
 * @brief Shared transfer speed formatting.
 */

export module isocmd.backend.units.speed;

import std;

/**
 * @brief Converts MiB/s to decimal kB/s, MB/s or GB/s with one decimal place.
 */
export std::string formatSpeed(double mibPerSec);
