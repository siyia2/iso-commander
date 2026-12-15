// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file formatting.cppm
 * @brief Formatting of USB transfer rates, sizes and elapsed times.
 */

export module isocmd.write2usb.util.formatting;

import std;
import isocmd.write2usb.util.writeState;

export {
	// --- Filesystem & Formatting Utilities ---

	/**
	 * @brief Formats a byte count using powers of 1024, labelled KB, MB or GB.
	 */
	std::string formatFileSize(std::uint64_t size);

	/**
	 * @brief Formats a speed in MiB/s with one decimal place, labelled MB/s or KB/s.
	 */
	std::string formatSpeed(double mbPerSec);


}
