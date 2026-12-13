// SPDX-License-Identifier: GPL-3.0-or-later

// Tracks terminal dimensions for progress bars using SIGWINCH and a self-pipe,
// with on-demand polling when signal-based notification is unavailable.

module isocmd.ui.bar.progressBarResizeWatcher;

import std;
import isocmd.platform.posix;
import isocmd.ui.cli.termSize;

namespace rendering_detail {
	namespace {

		/// Write end of the self-pipe the SIGWINCH handler pokes. -1 = no watcher.
		inline std::atomic<int> progressWinchFd{-1};

		/// Set by the SIGWINCH handler, cleared when the size is re-read.
		inline std::atomic<bool> progressWinchDirty{false};

		/// Set around the handler's write() so closeWake() can wait for it.
		inline std::atomic<bool> progressWinchInHandler{false};

		/// Handler installed before ours; forwarded to preserve existing handling.
		inline posix::SignalAction previousProgressWinch {};

		/// Serializes closeWake() calls; the atomic handler flag tracks pending writes.
		inline std::mutex progressWinchCloseMutex;

		static_assert(
		    std::atomic<int>::is_always_lock_free &&
		    std::atomic<bool>::is_always_lock_free,
		    "handler state must be lock-free to be used from a signal handler");

		/**
		 * @brief SIGWINCH handler.
		 *
		 * Marks the terminal size dirty and writes to the non-blocking self-pipe.
		 * Restores errno before forwarding the signal to the previous custom handler.
		 *
		 * @param sig Signal number.
		 * @param info Signal information supplied by sigaction.
		 * @param ctx Signal context supplied by sigaction.
		 */
		inline void onProgressWinch(int sig, posix::siginfo_t* info, void* ctx) {

			const int savedErrno = posix::error();

			progressWinchDirty.store(true, std::memory_order_release);

			progressWinchInHandler.store(true, std::memory_order_seq_cst);

			const int fd = progressWinchFd.load(std::memory_order_acquire);

			if (fd >= 0) {
				const char b = 1;
				posix::ssize_t r;
				do {
					r = posix::write(fd, &b, 1);
				} while (r < 0 && posix::error() == posix::kEINTR);
				// EAGAIN means the pipe is already readable.
			}

			progressWinchInHandler.store(false, std::memory_order_release);

			posix::error() = savedErrno;

			if (posix::signalHandler(previousProgressWinch) == posix::defaultSignal() ||
			    posix::signalHandler(previousProgressWinch) == posix::ignoreSignal()) {
				return;
			}

			if (previousProgressWinch.sa_flags & posix::kSA_SIGINFO) {
				if (posix::signalAction(previousProgressWinch)) {
					posix::signalAction(previousProgressWinch)(sig, info, ctx);
				}
			} else {
				posix::signalHandler(previousProgressWinch)(sig);
			}

		}

	} // namespace
} // namespace rendering_detail

/**
 * @brief Cache the initial terminal size and install resize notification.
 *
 * Uses a non-blocking, close-on-exec self-pipe and a SIGWINCH handler.
 * Falls back to polling if another watcher is active or setup fails.
 */
ProgressBarResizeWatcher::ProgressBarResizeWatcher() {

	update();

	if (rendering_detail::progressWinchFd.load(std::memory_order_acquire) >= 0) {
		polling_ = true;
		return;
	}

	if (posix::pipe2(wake_, posix::kO_NONBLOCK | posix::kO_CLOEXEC) != 0) {
		wake_[0] = wake_[1] = -1;
		polling_ = true;
		return;
	}

	rendering_detail::progressWinchFd.store(wake_[1], std::memory_order_release);

	posix::SignalAction sa {};
	posix::signalAction(sa) = rendering_detail::onProgressWinch;
	sa.sa_flags = posix::kSA_SIGINFO | posix::kSA_RESTART;
	posix::sigemptyset(&sa.sa_mask);

	if (posix::sigaction(posix::kSIGWINCH, &sa, &rendering_detail::previousProgressWinch) != 0) {
		closeWake();
		polling_ = true;
		return;
	}

	installed_ = true;

}

/** Restore the previous signal handler and release owned wake descriptors. */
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

	if (polling_ ||
	    rendering_detail::progressWinchDirty.exchange(false, std::memory_order_acquire)) {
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

	rendering_detail::progressWinchDirty.store(false, std::memory_order_release);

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

	if (wake_[0] < 0) {
		return;
	}

	char buf[64];

	while (posix::read(wake_[0], buf, sizeof buf) > 0) {
	}

}

/**
 * @brief Disable signal-based resize notification and switch to polling.
 *
 * Restores the previous SIGWINCH handler and closes the wake pipe if
 * notification was installed. Repeated calls have no effect.
 */
void ProgressBarResizeWatcher::stop() {

	if (!installed_) {
		return;
	}

	installed_ = false;

	// Restore the previous handler.
	posix::sigaction(posix::kSIGWINCH, &rendering_detail::previousProgressWinch, nullptr);

	// Disarm the descriptor and wait for any in-flight handler write.
	closeWake();

	polling_ = true;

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

/**
 * @brief Disarm and close the self-pipe.
 *
 * Serialize cleanup, invalidate the published write descriptor and wait
 * while the handler activity flag is set before closing owned descriptors.
 */
void ProgressBarResizeWatcher::closeWake() {

	std::lock_guard<std::mutex> lk(rendering_detail::progressWinchCloseMutex);

	rendering_detail::progressWinchFd.store(-1, std::memory_order_release);

	while (rendering_detail::progressWinchInHandler.load(std::memory_order_seq_cst)) {
		std::this_thread::yield();
	}

	for (int& fd : wake_) {
		if (fd >= 0) {
			posix::close(fd);
			fd = -1;
		}
	}

}
