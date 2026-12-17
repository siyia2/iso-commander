// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file formatting.cpp
 * @brief Formatting of USB filenames, sizes and transfer rates.
 */

module isocmd.write2usb.util.formatting;

import std;
import isocmd.ui.cli.textWidth;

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

/**
 * @brief Shortens an ISO filename using an ellipsis and preserves its extension.
 *
 * Returns names that fit unchanged. Otherwise, a case-insensitive .iso suffix
 * is separated from the stem and restored with its original case after clipping.
 * At least four stem code points are retained, so the result may exceed the
 * requested width. If the stem needs no clipping, the original name is returned.
 *
 * - @p name UTF-8 filename, with or without an ISO extension.
 * - @p maxCols Approximate column budget, subject to the minimum stem length.
 * @return Original filename or a shortened name containing an ellipsis.
 */
std::string truncateIsoName(const std::string& name, std::size_t maxCols) {

	if (utf8Cols(name) <= maxCols) return name;

	std::string ext;
	std::string stem = name;
	if (name.size() >= 4) {
		const std::string tail = name.substr(name.size() - 4);
		if (tail[0] == '.' &&
			std::tolower(static_cast<unsigned char>(tail[1])) == 'i' &&
			std::tolower(static_cast<unsigned char>(tail[2])) == 's' &&
			std::tolower(static_cast<unsigned char>(tail[3])) == 'o') {
			ext  = tail;
			stem = name.substr(0, name.size() - 4);
		}
	}

	constexpr std::size_t MIN_STEM = 4;
	const std::size_t overhead = 1 + utf8Cols(ext);
	const std::size_t keep = std::max(MIN_STEM, maxCols > overhead ? maxCols - overhead : 0);

	std::string out;
	std::size_t cols = 0, i = 0;
	while (i < stem.size() && cols < keep) {
		std::size_t len = 1;
		while (i + len < stem.size() &&
			(static_cast<unsigned char>(stem[i + len]) & 0xC0) == 0x80) ++len;
		out.append(stem, i, len);
		i += len;
		++cols;
	}
	if (i >= stem.size()) return name;

	out += "\u2026";
	out += ext;
	return out;

}
