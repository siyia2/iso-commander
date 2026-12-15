// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file formatting.cpp
 * @brief Formatting of USB progress values and transfer rates.
 */

module isocmd.write2usb.util.formatting;

import std;

/**
 * @brief Formats a byte count as a human-readable size string.
 *
 * Uses binary scaling (powers of 1024), displayed as KB, MB or GB with
 * two decimal places depending on the magnitude of @p size.
 *
 * @param size Raw size in bytes.
 * @return Formatted string such as @c "4.70 GB" or @c "720.00 MB".
 */
std::string formatFileSize(std::uint64_t size) {

	std::ostringstream oss;
	if (size < 1024 * 1024) {
		oss << std::fixed << std::setprecision(2)
			<< static_cast<double>(size) / 1024 << " KB";
	} else if (size < 1024ULL * 1024 * 1024) {
		oss << std::fixed << std::setprecision(2)
			<< static_cast<double>(size) / (1024 * 1024) << " MB";
	} else {
		oss << std::fixed << std::setprecision(2)
			<< static_cast<double>(size) / (1024ULL * 1024 * 1024) << " GB";
	}
	return oss.str();

}

/**
 * @brief Formats a write speed as a human-readable string.
 *
 * Returns KB/s for speeds below 0.1 MB/s, otherwise MB/s, both with one
 * decimal place.
 *
 * @param mbPerSec Transfer speed in mebibytes per second (displayed as MB/s).
 * @return Formatted string such as @c "45.3 MB/s" or @c "98.4 KB/s".
 */
std::string formatSpeed(double mbPerSec) {

	std::ostringstream oss;
	oss << std::fixed << std::setprecision(1);
	if (mbPerSec < 0.1) {
		oss << (mbPerSec * 1024) << " KB/s";
	} else {
		oss << mbPerSec << " MB/s";
	}
	return oss.str();

}

