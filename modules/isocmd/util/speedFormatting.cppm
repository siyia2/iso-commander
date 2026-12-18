// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file speedFormatting.cppm
 * @brief Shared transfer speed formatting.
 */

export module isocmd.util.speedFormatting;

import std;

/**
 * @brief Formats MiB/s with one decimal place and KB/s, MB/s or GB/s labels.
 */
export std::string formatSpeed(double mbPerSec);
