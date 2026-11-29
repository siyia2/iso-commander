// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file textWidth.cpp
 * @brief UTF-8 width estimation, ANSI-aware clipping and ISO filename truncation.
 *
 * Each UTF-8 code point is treated as one column. These helpers do not account
 * for combining characters, wide glyphs or grapheme clusters.
 */

import std;
import isocmd.write2usb.ui.textWidth;

/**
 * @brief Counts UTF-8 code points as an approximate display width.
 *
 * Counts non-continuation bytes without validating the UTF-8 encoding.
 *
 * @param s UTF-8 encoded input string.
 * @return Number of code points, assuming valid UTF-8 input.
 */
std::size_t utf8Width(const std::string& s) {

	std::size_t w = 0;
	for (unsigned char c : s)
	    if ((c & 0xC0) != 0x80) ++w;
	return w;

}

/**
 * @brief Estimates visible text width, excluding ANSI CSI escape sequences.
 *
 * Skips CSI sequences from ESC [ through their final byte (0x40-0x7E),
 * or through the end of the string if incomplete. All other UTF-8 code
 * points count as one column.
 *
 * @param s Input string, possibly containing ANSI CSI escapes.
 * @return Approximate visible width in code points.
 */
std::size_t visibleWidth(const std::string& s) {

	std::size_t w = 0;
	for (std::size_t i = 0; i < s.size(); ) {
		const unsigned char c = static_cast<unsigned char>(s[i]);
		if (c == 0x1B && i + 1 < s.size() && s[i + 1] == '[') {
			i += 2;
			while (i < s.size() && !(s[i] >= 0x40 && s[i] <= 0x7E)) ++i;
			if (i < s.size()) ++i;
			continue;
		}
		if ((c & 0xC0) != 0x80) ++w;
		++i;
	}
	return w;

}

/**
 * @brief Clips text to an approximate column budget without splitting UTF-8 code points.
 *
 * Copies ANSI CSI sequences unchanged without counting them toward the budget.
 * Stops before the next code point that would exceed the limit, retaining CSI
 * sequences encountered before that point. The caller handles any colour reset.
 *
 * @param s Input string, possibly containing ANSI CSI escapes.
 * @param maxCols Maximum number of visible code points to retain.
 * @return Clipped prefix, including any retained escape sequences.
 */
std::string clipToWidth(const std::string& s, std::size_t maxCols) {

	std::string out;
	out.reserve(s.size());
	std::size_t w = 0;
	for (std::size_t i = 0; i < s.size(); ) {
		if (static_cast<unsigned char>(s[i]) == 0x1B && i + 1 < s.size() && s[i + 1] == '[') {
			std::size_t j = i + 2;
			while (j < s.size() && !(s[j] >= 0x40 && s[j] <= 0x7E)) ++j;
			if (j < s.size()) ++j;
			out.append(s, i, j - i);
			i = j;
			continue;
		}
		std::size_t len = 1;
		while (i + len < s.size() &&
		    (static_cast<unsigned char>(s[i + len]) & 0xC0) == 0x80) ++len;
		if (w >= maxCols) break;
		out.append(s, i, len);
		i += len;
		++w;
	}
	return out;

}

/**
 * @brief Shortens an ISO filename using an ellipsis and preserves its extension.
 *
 * Returns names that fit unchanged. Otherwise, a case-insensitive .iso suffix
 * is separated from the stem and restored with its original case after clipping.
 * At least four stem code points are retained, so the result may exceed the
 * requested width. If the stem needs no clipping, the original name is returned.
 *
 * @param name UTF-8 filename, with or without an ISO extension.
 * @param maxCols Approximate column budget, subject to the minimum stem length.
 * @return Original filename or a shortened name containing an ellipsis.
 */
std::string truncateIsoName(const std::string& name, std::size_t maxCols) {

	if (utf8Width(name) <= maxCols) return name;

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
	const std::size_t overhead = 1 + utf8Width(ext);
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
