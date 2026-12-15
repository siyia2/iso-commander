// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file progressBarResizeWatcher.cpp
 * @brief Resize monitoring and repaint requests for progress bars.
 */

// Tracks terminal dimensions for progress bars using SIGWINCH and a self-pipe,
// with on-demand polling when signal-based notification is unavailable.

module isocmd.ui.bar.progressBarResizeWatcher;

import std;
import isocmd.ui.cli.resizeChannel;
import isocmd.platform.posix;
import isocmd.ui.cli.termSize;

using ProgressWake = ResizeChannel<ResizeOwner::Progress>;

/**
 * @brief Initialize the dimension cache and attempt to install resize notifications.
 */
ProgressBarResizeWatcher::ProgressBarResizeWatcher() {

	update();

	wakeFd_ = ProgressWake::start() ? ProgressWake::fd() : -1;

}

/**
 * @brief Restore signal handling and release the progress wake channel.
 */
ProgressBarResizeWatcher::~ProgressBarResizeWatcher() {

	stop();

}

/**
 * @brief Decode the atomically cached terminal dimensions.
 *
 * Columns occupy the upper 32 bits and rows the lower 32 bits.
 *
 * @return Cached terminal size.
 */
TermSize ProgressBarResizeWatcher::unpack() const {

	const std::uint64_t v = packed_.load(std::memory_order_relaxed);

	return {
		static_cast<std::size_t>(v >> 32),
		static_cast<std::size_t>(v & 0xFFFFFFFFu)
	};

}

/**
 * @brief Return the current cached terminal size.
 *
 * Re-query the terminal when a resize is pending or polling mode is active.
 *
 * @return Latest cached dimensions, retained if the query fails.
 */
TermSize ProgressBarResizeWatcher::get() {

	if (wakeFd_ < 0 || ProgressWake::pending()) {
		update();
	}

	return unpack();

}

/**
 * @brief Clear the pending resize flag and query the terminal unconditionally.
 *
 * @return Latest cached dimensions, retained if the query fails.
 */
TermSize ProgressBarResizeWatcher::refresh() {

	ProgressWake::pending();

	update();

	return unpack();

}

/**
 * @brief Consume pending wake bytes from the non-blocking self-pipe.
 *
 * Does nothing when the read descriptor is unavailable. The resize dirty
 * flag is managed separately by get() and refresh().
 */
void ProgressBarResizeWatcher::drainWake() const {

	if (wakeFd_ < 0) return;

	char buf[64];

	while (posix::read(wakeFd_, buf, sizeof buf) > 0) {
	}

}

/**
 * @brief Disable signal-based resize notification and switch to polling.
 *
 * Restores the previous SIGWINCH handler and closes the wake pipe if
 * notification was installed. Repeated calls have no effect.
 */
void ProgressBarResizeWatcher::stop() {

	if (std::exchange(wakeFd_, -1) >= 0)
		ProgressWake::stop();
}

/**
 * @brief Query stdout for valid terminal dimensions and update the cache.
 *
 * Retains the previous dimensions if ioctl fails or either dimension is zero.
 *
 * @return True if the cached dimensions changed; false otherwise.
 */
bool ProgressBarResizeWatcher::update() {

	posix::winsize ws {};

	if (posix::ioctl(posix::kSTDOUT_FILENO, posix::kTIOCGWINSZ, &ws) != 0 ||
		ws.ws_col == 0 || ws.ws_row == 0) {
		return false;
	}

	const std::uint64_t v =
		(std::uint64_t{ws.ws_col} << 32) | std::uint64_t{ws.ws_row};

	return packed_.exchange(v, std::memory_order_relaxed) != v;

}
