// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file signalsAndTermios.cpp
 * @brief Signal handling and terminal mode management.
 */

module isocmd.common.input.terminalControl;

import std;
import isocmd.common.platform.posix;
import isocmd.common.input.lineEditor.lineEditor;
import isocmd.common.infra.cancellation;
import isocmd.common.infra.instanceLockState;

/**
 * @brief Disables EOF (Ctrl+D) processing in the terminal.
 * @details Modifies the termios control characters to disable VEOF.
 * This prevents the program from receiving an EOF signal which usually
 * terminates a shell or input loop.
 */
void disable_ctrl_d() {
	posix::termios term;
	if (posix::tcgetattr(posix::kSTDIN_FILENO, &term) == 0) {
		term.c_cc[posix::kVEOF] = posix::k_POSIX_VDISABLE;
		posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSANOW, &term);
	}
}

/**
 * @brief Re-enables EOF (Ctrl+D) processing.
 * @details Restores VEOF to the standard ASCII 4 (End of Transmission).
 */
void enable_ctrl_d() {
	posix::termios term;
	if (posix::tcgetattr(posix::kSTDIN_FILENO, &term) == 0) {
		term.c_cc[posix::kVEOF] = 4; // Standard default for most Unix systems
		posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSANOW, &term);
	}
}

/**
 * @brief Discards any unread data in the terminal input buffer.
 */
void flushStdin() {
	editorDiscardPendingInput();
	posix::tcflush(posix::kSTDIN_FILENO, posix::kTCIFLUSH);
}

/**
 * @brief Disables canonical mode and echoing.
 * @details Used during heavy processing or custom UI rendering to prevent
 * user keystrokes from appearing on the screen or being buffered as line input.
 */
void disableInput() {
	posix::termios term;
	if (posix::tcgetattr(posix::kSTDIN_FILENO, &term) == 0) {
		term.c_lflag &= ~(posix::kICANON | posix::kECHO);
		posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSANOW, &term);
	}
}

/**
 * @brief Restores standard canonical input and echoing.
 */
void restoreInput() {
	posix::termios term;
	if (posix::tcgetattr(posix::kSTDIN_FILENO, &term) == 0) {
		term.c_lflag |= posix::kICANON | posix::kECHO;
		posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSANOW, &term);
	}
}

/**
 * @brief Configures the environment to ignore SIGINT (Ctrl+C).
 * @details The native editor leaves signals to the application;
 * this sets the process SIGINT handler to SIG_IGN.
 */
void setupLineEditorToIgnoreCtrlC() {
	// The native editor leaves signal handling to the application.

	posix::SignalAction sa_ignore;
	posix::signalHandler(sa_ignore) = posix::ignoreSignal();
	posix::sigemptyset(&sa_ignore.sa_mask);
	sa_ignore.sa_flags = 0;
	posix::sigaction(posix::kSIGINT, &sa_ignore, nullptr);
}

/**
 * @brief Internal handler for cancellation signals.
 *
 * @param signal The signal number caught (expected SIGINT).
 */
void signalHandlerCancellations(int signal) {
	if (signal == posix::kSIGINT) {
		// Atomic flag used by worker threads to stop processing
		GlobalState::g_operationCancelled = true;
	}
}

/**
 * @brief Sets up a handler to catch Ctrl+C for graceful cancellation.
 * @details Instead of terminating, the program sets a global flag
 * allowing current tasks to finish or clean up before returning.
 */
void setupSignalHandlerCancellations() {
	posix::SignalAction sa;
	posix::signalHandler(sa) = signalHandlerCancellations;
	posix::sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0;
	posix::sigaction(posix::kSIGINT, &sa, nullptr);
}

/**
 * @brief Global termination signal handler.
 * @details Handles fatal signals or exits by cleaning up UI buffers
 * and releasing filesystem locks before terminating.
 * @param signum The signal number triggering the exit.
 */
void signalHandler(int signum) {
	// Ensure the terminal isn't left in a messy state
	clearScrollBuffer();

	// Release global lock if held
	if (GlobalState::lockFileDescriptor != -1) {
		posix::close(GlobalState::lockFileDescriptor);
	}

	std::exit(signum);
}

/**
 * @brief Clears the terminal screen and requests clearing of the scrollback
 * buffer.
 *
 * Emits ANSI escapes in this order: \033[2J (clear screen), \033[3J (request
 * scrollback clear), \033[H (cursor home), \033[0m (reset attributes). The
 * scrollback clear is terminal-dependent: some terminals support it, others
 * ignore or interpret \033[3J differently, so it should not be relied on as a
 * guaranteed reset. Writes via std::cout without flushing and does not touch
 * line-editor state; calling it while the line editor is active may leave the prompt /
 * line-editing state inconsistent.
 */
void clearScrollBuffer() {
	std::cout << "\033[2J\033[3J\033[H\033[0m";
}
