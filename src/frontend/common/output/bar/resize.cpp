// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file resize.cpp
 * @brief Resize monitoring and repaint requests for progress bars.
 */

/**
 * Tracks terminal dimensions for progress bars using SIGWINCH and a self-pipe,
 * with on-demand polling when signal-based notification is unavailable.
 */

module isocmd.frontend.common.output.bar.resize;

import std;
import isocmd.frontend.common.terminal.resizeChannel;
import isocmd.backend.platform.posix;
import isocmd.frontend.common.terminal.size;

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
 * @brief Keep the session fallback independent of other screens.
 */
TermSize ProgressBarResizeWatcher::update() {
	const auto size = queryTerminalSize();
	if (size.known()) {
		size_ = size;
	}
	return size_;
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

	return size_;
}

/**
 * @brief Clear the pending resize flag and query the terminal unconditionally.
 *
 * @return Latest cached dimensions, retained if the query fails.
 */
TermSize ProgressBarResizeWatcher::refresh() {
	ProgressWake::pending();

	return update();
}

/**
 * @brief Consume pending wake bytes from the non-blocking self-pipe.
 *
 * Does nothing when the read descriptor is unavailable. The resize dirty
 * flag is managed separately by get() and refresh().
 */
void ProgressBarResizeWatcher::drainWake() const {
	if (wakeFd_ < 0) {
		return;
	}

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
	if (std::exchange(wakeFd_, -1) >= 0) {
		ProgressWake::stop();
	}
}
