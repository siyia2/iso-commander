// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file progressBarResizeWatcher.cppm
 * @brief Terminal resize notifications for active progress displays.
 */

export module isocmd.ui.bar.progressBarResizeWatcher;

import std;
import isocmd.ui.cli.termSize;

export {

	/**
	 * @brief Tracks terminal dimensions and wakes the progress render loop
	 *        immediately when SIGWINCH is received.
	 *
	 * Installs a SIGWINCH handler that marks the size dirty and writes to a
	 * non-blocking self-pipe. The progress render loop polls the pipe together
	 * with stdin, avoiding the need for a background polling thread.
	 *
	 * Terminal dimensions are re-read only when the dirty flag is set, unless
	 * fallback polling is active. The dimensions are stored in a packed atomic
	 * value so readers never observe a torn columns/rows pair.
	 *
	 * @par Hardening
	 * Failed queries and zero dimensions never overwrite the last known good
	 * size. Before the first successful query, the fallback is 80x24.
	 *
	 * @par Fallback
	 * If the pipe or signal handler cannot be installed, or another progress
	 * watcher is already installed, get() re-reads the dimensions on every call.
	 * The render loop's normal timeout still detects terminal changes.
	 *
	 * @par Threading
	 * No background thread is created. All terminal drawing remains on the
	 * calling thread. Only one ProgressBarResizeWatcher may be installed at a time.
	 *
	 * @par Close/write ordering
	 * stop() restores the previous SIGWINCH handler, disarms the pipe descriptor,
	 * waits for an in-flight handler write to finish, and then closes the pipe.
	 */
	class ProgressBarResizeWatcher {
	public:
		/**
		 * @brief Creates the watcher and installs the SIGWINCH handler.
		 */
		ProgressBarResizeWatcher();

		/**
		 * @brief Restore signal handling and release the progress wake channel.
		 */
		~ProgressBarResizeWatcher();

		/**
		 * @brief Disallow copy construction of this ProgressBarResizeWatcher instance.
		 */
		ProgressBarResizeWatcher(const ProgressBarResizeWatcher&) = delete;

		/**
		 * @brief Disallow copy assignment of this ProgressBarResizeWatcher instance.
		 */
		ProgressBarResizeWatcher& operator=(const ProgressBarResizeWatcher&) = delete;

		/**
		 * @brief Returns the last known good terminal dimensions.
		 *
		 * Re-reads the terminal only when SIGWINCH has marked the size dirty
		 * or fallback polling is active.
		 */
		TermSize get();

		/**
		 * @brief Forces a synchronous terminal-size query.
		 *
		 * Useful immediately before printing the final report.
		 */
		TermSize refresh();

		/**
		 * @brief Read end of the self-pipe for poll(), or -1 if unavailable.
		 */
		int wakeFd() const { return wakeFd_; }

		/**
		 * @brief Empties the self-pipe after poll() reports it readable.
		 */
		void drainWake() const;

		/**
		 * @brief Restores the previous SIGWINCH handler and closes the pipe.
		 *
		 * Safe to call more than once.
		 */
		void stop();

	private:
		/**
		 * @brief Refresh the cached dimensions and indicate whether they changed.
		 */
		bool update();

		/**
		 * @brief Decode the atomically cached terminal dimensions.
		 */
		TermSize unpack() const;

		std::atomic<std::uint64_t> packed_{(std::uint64_t{80} << 32) | 24u};

		int wakeFd_ = -1;
	};
}
