// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file terminalSize.cpp
 * @brief Terminal dimensions and prompt repaint helpers.
 */

module isocmd.common.ui.terminal.terminalSize;

import std;
import isocmd.common.platform.posix;

/**
 * @brief Return an unknown size if stdout has no usable terminal dimensions.
 */
TermSize queryTerminalSize() {
	posix::winsize ws{};
	if (posix::ioctl(posix::kSTDOUT_FILENO, posix::kTIOCGWINSZ, &ws) != 0) {
		return {};
	}
	return {ws.ws_col, ws.ws_row};
}

/**
 * @brief Retain the last valid pair atomically for callers on different threads.
 */
TermSize terminalSize() {
	static std::atomic<std::uint64_t> lastGood{0};
	const auto size = queryTerminalSize();
	if (size.known()) {
		lastGood.store((std::uint64_t{size.cols} << 32) | size.rows, std::memory_order_relaxed);
		return size;
	}

	const auto packed = lastGood.load(std::memory_order_relaxed);
	return {static_cast<std::size_t>(packed >> 32), static_cast<std::size_t>(packed & 0xFFFFFFFFu)};
}

/**
 * @brief Extracts the prompt header for repainting after a resize.
 *
 * Copies everything before the final newline, omitting the line editor's
 * invisible-text markers (\001 and \002) while retaining ANSI sequences.
 *
 * - @p prompt Full line editor prompt.
 * @return Header without its final newline, or empty if no newline exists.
 */
std::string promptHeaderForRepaint(std::string_view prompt) {
	const std::size_t nl = prompt.rfind('\n');

	if (nl == std::string_view::npos) {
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
