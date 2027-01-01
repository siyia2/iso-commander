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

std::size_t visibleWidth(
	std::string_view s,
	std::size_t from) {
	return measure(s, from, s.npos).first;
}

std::size_t utf8Cols(std::string_view s) noexcept {
	return std::ranges::count_if(s, [](unsigned char byte) {
		return (byte & 0xC0) != 0x80;
	});
}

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
