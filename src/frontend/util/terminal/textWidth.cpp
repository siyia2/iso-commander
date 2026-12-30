// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file textWidth.cpp
 * @brief Shared approximate UTF-8 width and ANSI CSI clipping.
 */

module isocmd.frontend.util.terminal.textWidth;

import std;

namespace {
	/**
	 * @brief Finds the end of a CSI escape sequence.
	 *
	 * If s[i] starts a CSI escape sequence, returns the index just past it;
	 * otherwise returns i.
	 */
	std::size_t textWidthCsiEnd(std::string_view s, std::size_t i) {
		if (s[i] != '\x1b' || i + 1 == s.size() || s[i + 1] != '[') {
			return i;
		}

		auto j = i + 2;
		while (j < s.size()) {
			const auto byte = s[j++];
			if (byte >= 0x40 && byte <= 0x7E) {
				break;
			}
		}
		return j;
	}

	/**
	 * @brief Returns the byte length of the UTF-8 character starting at s[i].
	 */
	std::size_t textWidthCharLength(std::string_view s, std::size_t i) {
		std::size_t len = 1;

		while (i + len < s.size() &&
			(static_cast<unsigned char>(s[i + len]) & 0xC0) == 0x80) {
			++len;
		}

		return len;
	}

	/**
	 * @brief Count columns through the first overflow and record where an ellipsis would fit.
	 */
	std::pair<std::size_t, std::size_t> measure(std::string_view s, std::size_t from, std::size_t limit) {
		std::size_t width = 0, cut = s.npos;
		for (auto i = from; i < s.size();) {
			const auto end = textWidthCsiEnd(s, i);
			if (end != i) {
				i = end;
				continue;
			}
			if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80 && ++width >= limit) {
				if (width > limit) {
					break;
				}
				cut = i;
			}
			++i;
		}
		return {width, cut};
	}
} // namespace

/**
 * @brief Estimates visible width from a byte offset, ignoring ANSI CSI escapes.
 *
 * Skips CSI sequences through their final byte or the end of the string
 * if incomplete. Counts non-continuation UTF-8 bytes as one column each.
 * Other escape sequence types are not parsed.
 *
 * - @p s Input string, possibly containing ANSI CSI escapes.
 * - @p from Starting byte offset.
 * @return Approximate visible width of the suffix, or zero past the end.
 */
std::size_t visibleWidth(
	std::string_view s,
	std::size_t from) {
	return measure(s, from, s.npos).first;
}

/**
 * @brief Counts UTF-8 code points as an approximate column width.
 *
 * Counts non-continuation bytes without validating the encoding or
 * interpreting ANSI escape sequences.
 *
 * - @p s Plain UTF-8 string.
 * @return Number of code points, assuming valid UTF-8 input.
 */
std::size_t utf8Cols(std::string_view s) noexcept {
	return std::ranges::count_if(s, [](unsigned char byte) {
		return (byte & 0xC0) != 0x80;
	});
}

/**
 * @brief Returns a suffix containing up to the requested UTF-8 code points.
 *
 * Scans backward over continuation bytes to avoid splitting a valid
 * multi-byte character. Returns the entire view if it is short enough.
 *
 * - @p s Plain UTF-8 string.
 * - @p cols Maximum number of trailing code points to retain.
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
	if (maxCols < 2 || from >= out.size() || out.size() - from <= maxCols) {
		return;
	}

	const auto [w, cutAt] = measure(out, from, maxCols);
	if (w > maxCols && cutAt != std::string::npos) {
		out.resize(cutAt);
		out.append("\u2026");
	}
}

/**
 * @brief Clips one line to maxCols visible columns, keeping ANSI escapes intact.
 */
ClippedLine clippedPrefix(std::string_view s, std::size_t maxCols) {
	std::size_t i = 0, width = 0;
	while (i < s.size()) {
		const auto end = textWidthCsiEnd(s, i);
		if (end != i) {
			i = end;
			continue;
		}
		if (!maxCols) {
			break;
		}
		--maxCols;
		// An orphan continuation consumes the legacy clipping budget but has zero visible width.
		width += (static_cast<unsigned char>(s[i]) & 0xC0) != 0x80;
		i += textWidthCharLength(s, i);
	}
	return {s.substr(0, i), width};
}

/** @brief Return an owning copy for callers that cannot retain the input. */
std::string clipToWidth(std::string_view s, std::size_t maxCols) {
	return std::string(clippedPrefix(s, maxCols).text);
}

/**
 * @brief Fit a directory before a slash and reserved row text. A shorter view
 * needs a leading ellipsis. Omit the directory and slash for an empty optional.
 */
std::optional<std::string_view> fitListDirectory(
	std::string_view directory, std::size_t reservedCols, std::size_t usableCols) {
	if (!usableCols) {
		return directory;
	}
	if (usableCols <= reservedCols) {
		return std::nullopt;
	}

	const auto budget = usableCols - reservedCols - 1;
	if (directory.size() <= budget || utf8Cols(directory) <= budget) {
		return directory;
	}
	if (budget < 2) {
		return std::nullopt;
	}
	return tailColumns(directory, budget - 1);
}
