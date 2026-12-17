// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file formatting.cppm
 * @brief Formatting of USB filenames, sizes and transfer rates.
 */

export module isocmd.write2usb.util.formatting;

import std;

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

	/**
	 * @brief Shortens an ISO filename to fit a column budget, keeping ".iso".
	 *
	 * If @p name already fits in @p maxCols columns it is returned unchanged.
	 * Otherwise a trailing ".iso" extension (case-insensitive) is separated off,
	 * the stem is cut to maxCols minus (width of "…" + ".iso") columns (floored
	 * at 4), and the result is reconstructed as "stem….iso". Truncation walks
	 * whole UTF-8 code points, so a multi-byte sequence is never split.
	 *
	 * @par Stem floor
	 * MIN_STEM is 4 code points, so the returned string can exceed @p maxCols
	 * on narrow terminals: up to 9 code points with an ISO extension, or
	 * 5 without it. A stem of 4 or fewer code points is returned unchanged.
	 * Callers should clip the containing line with clipToWidth.
	 *
	 * @param name    Filename to shorten (may be empty, with or without a ".iso"
	 *                extension).
	 * @param maxCols Approximate column budget; 0 uses the minimum stem length.
	 * @return @p name unchanged if it fits or the stem is too short to truncate;
	 *         otherwise the shortened form, preserving the original extension case.
	 */
	std::string truncateIsoName(const std::string& name, std::size_t maxCols);

}
