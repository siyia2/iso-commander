// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file syncOutput.cppm
 * @brief Scoped synchronization of terminal output.
 */

export module isocmd.frontend.common.terminal.syncOutput;

import std;

export {
	/**
	 * @brief Synchronized-output (DEC mode 2026) control sequences, kept as named
	 * constants so callers that write the sequences by hand stay in sync
	 * with @ref SyncOutput.
	 */
	inline constexpr bool             kUseSynchronizedOutput = true;
	inline constexpr std::string_view kSyncBegin             = "\033[?2026h";
	inline constexpr std::string_view kSyncEnd               = "\033[?2026l";

	/**
	 * @brief scope guard that brackets a terminal repaint in DEC mode 2026
	 *        (synchronized output).
	 *
	 * Writes @c kSyncBegin (`CSI ? 2026 h`) on construction and @c kSyncEnd
	 * (`CSI ? 2026 l`) on destruction, so every `std::cout` write between the two
	 * is held by the terminal emulator and presented as a single atomic frame.
	 * Terminals that do not implement mode 2026 typically ignore the sequences.
	 *
	 * The destructor flushes, because the commit only happens when the closing
	 * sequence actually reaches the terminal; a buffered `?2026l` is not a commit.
	 *
	 * Nested guards on the UI thread share one envelope. A prompt may commit
	 * the entire frame immediately before waiting for input; the outstanding
	 * guards then become inert. Never hold an uncommitted frame across input waits.
	 */
	struct SyncOutput {
		/**
		 * @brief Begins a synchronized terminal output frame.
		 */
		SyncOutput();

		/**
		 * @brief Ends the synchronized output frame and flushes stdout.
		 */
		~SyncOutput();

		/**
		 * @brief Commit the current frame, including any enclosing guards, before input.
		 */
		static void commitPending();

		/**
		 * @brief Disallow copy construction of this SyncOutput instance.
		 */
		SyncOutput(const SyncOutput&)            = delete;

		/**
		 * @brief Disallow copy assignment of this SyncOutput instance.
		 */
		SyncOutput& operator=(const SyncOutput&) = delete;

	private:
		std::size_t generation_;
	};
}
