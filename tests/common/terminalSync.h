// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file terminalSync.h
 * @brief Declares synchronization markers and editor-session hooks for PTY tests.
 */

#pragma once

namespace isocmd_tests::terminal_sync {
	/**
	 * Non-printing, test-only PTY markers. Never emitted by the release binary.
	 */
	inline constexpr char input[] = "\033]777;ISOCMD-TEST-INPUT\007";
	inline constexpr char pause[] = "\033]777;ISOCMD-TEST-PAUSE\007";

	/**
	 * @brief Return the number of editor sessions observed by this test thread.
	 */
	unsigned long lineEditorSession() noexcept;

	/**
	 * @brief Increment the editor session count and emit the input synchronization marker.
	 */
	void lineEditorStarted() noexcept;

	/**
	 * @brief Schedule a resize from a worker during the next pause.
	 */
	void deliverWorkerResizeOnNextPause() noexcept;
} // namespace isocmd_tests::terminal_sync
