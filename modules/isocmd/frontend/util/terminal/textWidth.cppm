// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file textWidth.cppm
 * @brief Display width and clipping of UTF-8 text with ANSI escape sequences.
 */

export module isocmd.frontend.util.terminal.textWidth;

import std;

export {
	/**
	 * @brief Visible columns of a string that may contain ANSI CSI escapes.
	 *
	 * Counts UTF-8 code points as 1 column each and ANSI CSI escape sequences
	 * (`ESC [ … final byte in 0x40..0x7E`) as 0 columns.
	 *
	 * This is a code-point count, not full Unicode display width: East-Asian
	 * wide characters and emoji are counted as 1 column even though terminals
	 * usually render them as 2.
	 *
	 * Only CSI sequences are recognised. Incomplete CSI sequences are skipped
	 * through the end of the string. Other escape sequences are not parsed.
	 *
	 * @param s    String to measure, possibly containing ANSI CSI escapes and UTF-8.
	 * @param from Byte offset at which to start measuring (zero by default).
	 * @return Number of visible columns occupied by s[from..].
	 */
	std::size_t visibleWidth(
		std::string_view s,
		std::size_t from = 0);

	/**
	 * @brief Visible columns of a plain UTF-8 string.
	 *
	 * Counts UTF-8 code points as 1 column each, skipping continuation bytes.
	 *
	 * @param s Plain UTF-8 string.
	 * @return Number of visible columns.
	 */
	std::size_t utf8Cols(std::string_view s) noexcept;

	/**
	 * @brief The last @p cols code points of @p s.
	 *
	 * Returns the suffix of @p s that occupies the last @p cols visible columns,
	 * counted by UTF-8 code point.
	 *
	 * @param s    Plain UTF-8 string to take the tail of.
	 * @param cols Number of trailing code points to keep.
	 * @return A view into @p s covering its last @p cols code points.
	 */
	std::string_view tailColumns(
		std::string_view s,
		std::size_t cols) noexcept;

	/**
	 * @brief Fit a directory before a slash and reserved row text. A shorter view
	 * needs a leading ellipsis. Omit the directory and slash for an empty optional.
	 */
	std::optional<std::string_view> fitListDirectory(
		std::string_view directory, std::size_t reservedCols, std::size_t usableCols);

	/**
	 * @brief Cuts the row that starts at @c out[from] to at most @p maxCols
	 *        visible columns.
	 *
	 * If @p maxCols is at least two and the row is wider than @p maxCols,
	 * it is cut in place so that it ends
	 * with "…" and occupies exactly @p maxCols columns.
	 *
	 * ANSI CSI escapes before the cut are kept. A multi-byte character is
	 * never split.
	 */
	void fitRowToWidth(
		std::string& out,
		std::size_t from,
		std::size_t maxCols);

	/** @brief Borrowed prefix and its visible width. The input must outlive the view. */
	struct ClippedLine {
		std::string_view text;
		std::size_t width;
	};

	/** @brief Apply clipToWidth rules without copying, measuring the retained columns in the same pass. */
	ClippedLine clippedPrefix(std::string_view s, std::size_t maxCols);

	/**
	 * @brief Clips text to at most @p maxCols non-CSI UTF-8 code points.
	 *
	 * ANSI CSI escape sequences are copied through untouched and do not count
	 * toward the budget, so colours opened before the cut remain effective past
	 * it (the caller handles any reset it needs). UTF-8 multi-byte sequences
	 * are not split. CSI sequences encountered before the next over-budget
	 * code point are retained, including any trailing CSI sequences.
	 *
	 * @param s       Input string, possibly with ANSI escapes and UTF-8.
	 * @param maxCols Maximum code points to keep. 0 keeps only any leading
	 *                CSI sequences.
	 * @return Prefix of @p s within the approximate width budget.
	 */
	std::string clipToWidth(std::string_view s, std::size_t maxCols);
}
