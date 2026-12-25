// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file sizeFormatting.cppm
 * @brief Shared binary size formatting.
 */

export module isocmd.common.util.units.sizeFormatting;

import std;

/** @brief Automatically scales bytes using IEC units, two decimal places and a space before the unit. */
export std::string formatFileSize(double bytes);

/** @brief Formats database capacity as exact B below 1024, rounded KiB otherwise, with spaced units. */
export std::string formatDatabaseSize(std::uintmax_t bytes);
