// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file terminalControl.cppm
 * @brief Application signal handling and low-level terminal input control.
 */

export module isocmd.common.input.terminalControl;

export {
	/**
	 * 1. Signal & OS Interrupt Handling
	 * Should be initialized first to ensure app stability.
	 */
	/**
	 * @brief Configures the environment to ignore SIGINT (Ctrl+C).
	 */
	void setupLineEditorToIgnoreCtrlC();

	/**
	 * @brief Sets up a handler to catch Ctrl+C for graceful cancellation.
	 */
	void setupSignalHandlerCancellations();

	/**
	 * @brief Global termination signal handler.
	 */
	void signalHandler(int signum);

	/**
	 * 2. Low-Level Terminal State Management
	 * Direct interaction with termios and standard input buffers.
	 */
	/**
	 * @brief Disables canonical mode and echoing.
	 */
	void disableInput();

	/**
	 * @brief Restores standard canonical input and echoing.
	 */
	void restoreInput();

	/**
	 * @brief Discards any unread data in the terminal input buffer.
	 */
	void flushStdin();

	/**
	 * @brief Clears the terminal screen and requests clearing of the scrollback buffer.
	 */
	void clearScrollBuffer();

	/**
	 * 3. Input Stream Logic (Ctrl-D / EOF)
	 * Specialized toggles for handling the End-Of-File character.
	 */
	/**
	 * @brief Disables EOF (Ctrl+D) processing in the terminal.
	 */
	void disable_ctrl_d();

	/**
	 * @brief Re-enables EOF (Ctrl+D) processing.
	 */
	void enable_ctrl_d();
}
