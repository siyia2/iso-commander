// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file termSize.cpp
 * @brief Terminal dimensions, approximate UTF-8 widths and prompt repaint helpers.
 *
 * Width calculations count UTF-8 code points as single columns rather than
 * measuring grapheme clusters, combining marks or wide terminal glyphs.
 */

import std;
import isocmd.platform.posix;
import isocmd.ui.cli.termSize;

/**
 * @brief Queries the terminal dimensions and caches the last valid size.
 *
 * Reads TIOCGWINSZ from stdout. If the query fails or returns a zero
 * dimension, falls back to the last successful reading. Both dimensions
 * are packed into one atomic value to prevent torn pairs across threads.
 *
 * @return Terminal columns and rows, or {0, 0} before the first valid query.
 */
TermSize terminalSize() {

	static std::atomic<std::uint64_t> lastGood{0};

	posix::winsize ws{};

	if (posix::ioctl(posix::kSTDOUT_FILENO, posix::kTIOCGWINSZ, &ws) == 0 &&
	    ws.ws_col > 0 && ws.ws_row > 0) {
		lastGood.store(
		    (std::uint64_t{ws.ws_col} << 32) | std::uint64_t{ws.ws_row},
		    std::memory_order_relaxed);

		return {ws.ws_col, ws.ws_row};
	}

	const std::uint64_t v = lastGood.load(std::memory_order_relaxed);

	return {
		static_cast<std::size_t>(v >> 32),
		static_cast<std::size_t>(v & 0xFFFFFFFFu)
	};

}

/**
 * @brief Estimates visible width from a byte offset, ignoring ANSI CSI escapes.
 *
 * Skips CSI sequences through their final byte or the end of the string
 * if incomplete. Counts non-continuation UTF-8 bytes as one column each.
 * Other escape sequence types are not parsed.
 *
 * @param s Input string, possibly containing ANSI CSI escapes.
 * @param from Starting byte offset.
 * @return Approximate visible width of the suffix, or zero past the end.
 */
std::size_t visibleWidthFrom(
    const std::string& s,
    std::size_t from) {

	std::size_t w = 0;

	for (std::size_t i = from; i < s.size();) {
		const unsigned char c = static_cast<unsigned char>(s[i]);

		if (c == 0x1B && i + 1 < s.size() && s[i + 1] == '[') {
			i += 2;

			while (i < s.size() &&
			       !(s[i] >= 0x40 && s[i] <= 0x7E)) {
				++i;
			}

			if (i < s.size()) {
				++i;
			}

			continue;
		}

		if ((c & 0xC0) != 0x80) {
			++w;
		}

		++i;
	}

	return w;

}

/**
 * @brief Counts UTF-8 code points as an approximate column width.
 *
 * Counts non-continuation bytes without validating the encoding or
 * interpreting ANSI escape sequences.
 *
 * @param s Plain UTF-8 string.
 * @return Number of code points, assuming valid UTF-8 input.
 */
std::size_t utf8Cols(std::string_view s) noexcept {

	std::size_t w = 0;

	for (unsigned char c : s) {
		if ((c & 0xC0) != 0x80) {
			++w;
		}
	}

	return w;

}

/**
 * @brief Returns a suffix containing up to the requested UTF-8 code points.
 *
 * Scans backward over continuation bytes to avoid splitting a valid
 * multi-byte character. Returns the entire view if it is short enough.
 *
 * @param s Plain UTF-8 string.
 * @param cols Maximum number of trailing code points to retain.
 * @return A view into the original string, or an empty view if cols is zero.
 */
std::string_view tailColumns(
    std::string_view s,
    std::size_t cols) noexcept {

	if (cols == 0) {
		return {};
	}

	std::size_t seen = 0;

	for (std::size_t i = s.size(); i > 0;) {
		--i;

		if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80 &&
		    ++seen == cols) {
			return s.substr(i);
		}
	}

	return s;

}

/**
 * @brief Truncates an overlong row in place and appends an ellipsis.
 *
 * Measures the suffix from the supplied byte offset, ignoring ANSI CSI
 * escapes and counting each UTF-8 code point as one column. Preserves
 * the prefix and any escape sequences before the cut without splitting
 * a valid UTF-8 character. Does not add an ANSI reset sequence.
 * Leaves the string unchanged if it fits or if maxCols is less than two.
 *
 * @param out Output string containing the row to fit.
 * @param from Byte offset marking the start of the row.
 * @param maxCols Approximate column budget, including the ellipsis.
 */
void fitRowToWidth(
    std::string& out,
    std::size_t from,
    std::size_t maxCols) {

	if (maxCols < 2) {
		return;
	}

	std::size_t w = 0;
	std::size_t cutAt = std::string::npos;

	for (std::size_t i = from; i < out.size();) {
		const unsigned char c = static_cast<unsigned char>(out[i]);

		if (c == 0x1B && i + 1 < out.size() && out[i + 1] == '[') {
			i += 2;

			while (i < out.size() &&
			       !(out[i] >= 0x40 && out[i] <= 0x7E)) {
				++i;
			}

			if (i < out.size()) {
				++i;
			}

			continue;
		}

		if ((c & 0xC0) != 0x80) {
			if (w == maxCols - 1) {
				cutAt = i;
			}

			++w;
		}

		++i;
	}

	if (w > maxCols && cutAt != std::string::npos) {
		out.resize(cutAt);
		out.append("\u2026");
	}

}

/**
 * @brief Extracts the prompt header for repainting after a resize.
 *
 * Copies everything before the final newline, omitting the line editor's
 * invisible-text markers (\001 and \002) while retaining ANSI sequences.
 *
 * @param prompt Full line editor prompt.
 * @return Header without its final newline, or empty if no newline exists.
 */
std::string promptHeaderForRepaint(const std::string& prompt) {

	const std::size_t nl = prompt.rfind('\n');

	if (nl == std::string::npos) {
		return {};
	}

	std::string out;
	out.reserve(nl);

	for (std::size_t i = 0; i < nl; ++i) {
		const char c = prompt[i];

		if (c != '\001' && c != '\002') {
			out.push_back(c);
		}
	}

	return out;

}
