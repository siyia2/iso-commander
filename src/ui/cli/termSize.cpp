// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file termSize.cpp
 * @brief Terminal dimensions and prompt repaint helpers.
 */

module isocmd.ui.cli.termSize;

import std;
import isocmd.platform.posix;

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
