// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file truncate.cpp
 * @brief Formatting of USB filenames.
 */

module isocmd.frontend.util.write2usb.truncate;

import std;
import isocmd.frontend.util.terminal.textWidth;

std::string truncateIsoName(const std::string& name, std::size_t maxCols) {
	if (utf8Cols(name) <= maxCols) {
		return name;
	}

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
			(static_cast<unsigned char>(stem[i + len]) & 0xC0) == 0x80) {
			++len;
		}
		out.append(stem, i, len);
		i += len;
		++cols;
	}
	if (i >= stem.size()) {
		return name;
	}

	out += "\u2026";
	out += ext;
	return out;
}
