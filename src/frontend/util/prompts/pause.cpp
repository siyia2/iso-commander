// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file pause.cpp
 * @brief Prompt row positioning and resize-aware pauses.
 */

module isocmd.frontend.util.prompts.pause;

import std;
import isocmd.frontend.util.terminal.resizeChannel;
import isocmd.backend.platform.posix;
import isocmd.frontend.util.editor.lineEditor;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.util.terminal.syncOutput;
import isocmd.frontend.util.terminal.size;
import isocmd.frontend.util.display.themes;

namespace {
	using PauseWake = ResizeChannel<ResizeOwner::Pause>;

	/**
	 * @brief Restores std::cout to a usable state after a transient write
	 *        error and releases the terminal from potentially incomplete
	 *        synchronized-update or rendering state.
	 */
	void recoverCoutIfNeeded() {
		if (std::cout.good()) {
			return;
		}

		std::cout.clear();
		// End synchronized output, reset styles and margins, restore wrap and cursor.
		std::cout << "\033[?2026l\033[0m\033[r\033[?7h\033[?25h" << std::flush;
	}

	/**
	 * @brief Restore terminal input before unblocking resize notifications,
	 * including when initialization succeeds only in part.
	 */
	struct PauseGuard {
		posix::termios saved{};
		posix::sigset_t oldMask{};
		bool rawInput = false;
		bool blocked = false;
		bool listening = false;

		/**
		 * @brief Save the current terminal attributes and enable single-key input.
		 */
		bool enableRawInput() {
			if (posix::tcgetattr(posix::kSTDIN_FILENO, &saved) < 0) {
				return false;
			}

			posix::termios raw = saved;
			raw.c_lflag &= ~(posix::kICANON | posix::kECHO);
			raw.c_cc[posix::kVMIN]  = 1;
			raw.c_cc[posix::kVTIME] = 0;

			rawInput = posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSAFLUSH, &raw) == 0;
			return rawInput;
		}

		/**
		 * @brief Block resize signals outside ppoll and install the wake channel.
		 */
		bool watchResize() {
			posix::sigset_t block;
			posix::sigemptyset(&block);
			posix::sigaddset(&block, posix::kSIGWINCH);

			blocked = posix::sigprocmask(posix::kSIG_BLOCK, &block, &oldMask) == 0;
			if (blocked) {
				listening = PauseWake::start();
			}
			return listening;
		}

		/**
		 * @brief Release only the resources acquired by this prompt.
		 */
		~PauseGuard() {
			if (rawInput) {
				posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSAFLUSH, &saved);
			}
			if (listening) {
				PauseWake::stop();
			}
			if (blocked) {
				posix::sigprocmask(posix::kSIG_SETMASK, &oldMask, nullptr);
			}
		}
	};

	/**
	 * @brief Draws the prompt layout inside a synchronized output block and flushes stdout.
	 *
	 * @param prompt      Prompt text rendered after a leading newline.
	 * @param repaint     Optional callback invoked before the prompt to redraw preceding content.
	 * @param clearScreen When true, emits ANSI cursor-home and scrollback/screen clear sequences
	 *                    before redrawing.
	 */
	void renderPromptFrame(std::string_view prompt,
		const std::function<void()>& repaint,
		bool clearScreen) {
		if (const auto size = terminalSize(); size.known()) {
			editorSetScreenSize(static_cast<int>(size.rows), static_cast<int>(size.cols));
		}

		{
			SyncOutput sync;
			if (clearScreen) {
				std::cout << "\033[H\033[2J\033[3J";
			}
			if (repaint) {
				repaint();
			}
			std::cout << '\n' << color << prompt << UI::Palette::BoldReset;
		}
		std::cout.flush();
	}

	/**
	 * @brief Checks whether a byte should dismiss the prompt.
	 *
	 * Recognizes LF, CR, Ctrl+D (EOT, ASCII 4), and Esc (ASCII 27).
	 *
	 * @param ch Input byte read from standard input.
	 * @return true if the byte terminates the prompt loop; otherwise false.
	 */
	bool isDismissKey(char ch) { return ch == '\n' || ch == '\r' || ch == 4 || ch == 27; }

	/**
	 * @brief Waits for standard input readiness with an atomic signal mask and reads one byte.
	 *
	 * @param waitMask Signal mask applied during ppoll() to safely unmask SIGWINCH.
	 * @param outCh    Receives the byte read when input is available.
	 * @return  1 if a byte was read into @p outCh,
	 *          0 if input ended or encountered a non-recoverable poll/read error,
	 *         -1 if interrupted by a signal or woken without POLLIN and ready to retry.
	 */
	int pollAndReadKey(const posix::sigset_t& waitMask, char& outCh) {
		if (const int pending = editorTakePendingInput(); pending >= 0) {
			outCh = static_cast<char>(pending);
			return 1;
		}

		posix::pollfd fds[] = {
			{posix::kSTDIN_FILENO, posix::kPOLLIN, 0},
			{PauseWake::fd(), posix::kPOLLIN, 0}};
		// If pipe creation failed, periodically check the atomic flag instead.
		const posix::timespec fallback{0, 100'000'000};
		const int r = posix::ppoll(fds, 2, PauseWake::fd() < 0 ? &fallback : nullptr, &waitMask);

		if (r < 0) {
			return (posix::error() == posix::kEINTR) ? -1 : 0;
		}

		if (fds[1].revents & posix::kPOLLIN) {
			return -1;
		}

		if (fds[0].revents & (posix::kPOLLERR | posix::kPOLLHUP | posix::kPOLLNVAL)) {
			return 0;
		}

		if (!(fds[0].revents & posix::kPOLLIN)) {
			return -1;
		}

		const posix::ssize_t n = posix::read(posix::kSTDIN_FILENO, &outCh, 1);
		if (n < 0) {
			return (posix::error() == posix::kEINTR) ? -1 : 0;
		}

		return (n == 0) ? 0 : 1;
	}

	/**
	 * @brief Core implementation of the "press Enter to continue" prompt.
	 *
	 * Switches the terminal to raw mode (disabling canonical buffering and echo)
	 * so that special keys such as Enter, Esc, and Ctrl+D are caught immediately.
	 * With a repaint callback, resize events trigger a full redraw using escape sequences (\033[H\033[2J\033[3J)
	 * wrapped in synchronized updates (SyncOutput) to prevent flicker. SIGWINCH
	 * signals wake ppoll() through a nonblocking pipe even when delivered to another thread.
	 *
	 * @param prompt  Text to display after a leading newline.
	 * @param repaint Optional callback function to redraw content preceding the prompt. Leave empty to preserve external output.
	 */
	void pressEnterToImpl(std::string_view prompt,
		const std::function<void()>& repaint) {
		enable_ctrl_d();
		recoverCoutIfNeeded();

		PauseGuard guard;
		if (!guard.enableRawInput() || !guard.watchResize()) {
			return;
		}

		auto waitMask = guard.oldMask;
		posix::sigdelset(&waitMask, posix::kSIGWINCH);

		renderPromptFrame(prompt, repaint, false);
		SyncOutput::commitPending();

		for (;;) {
			recoverCoutIfNeeded();

			if (PauseWake::drain() && repaint) {
				renderPromptFrame(prompt, repaint, true);
			}

			char ch = '\0';
			const int status = pollAndReadKey(waitMask, ch);
			if (status < 0) {
				continue;
			}
			if (status == 0 || isDismissKey(ch)) {
				break;
			}
		}

		// Clean up and restore output state for subsequent lines.
		std::cout << '\n';
		std::cout.flush();
	}
} // namespace

/**
 * @brief Shows a retry prompt and repaints caller content on resize.
 */
void pressEnterToTryWithRepaint(const std::function<void()>& repaint) {
	pressEnterToImpl("\u21B5 to try again...", repaint);
}

/**
 * @brief Shows a return prompt and repaints caller content on resize.
 */
void pressEnterToReturnWithRepaint(const std::function<void()>& repaint) {
	pressEnterToImpl("\u21B5 to return...", repaint);
}

void pressEnterToReturnPreservingOutput() {
	pressEnterToImpl("\u21B5 to return...", {});
}

/**
 * @brief Shows a continuation prompt and repaints caller content on resize.
 */
void pressEnterToContinueWithRepaint(const std::function<void()>& repaint) {
	pressEnterToImpl("\u21B5 to continue...", repaint);
}

void rewindToPromptRow() {
	std::cout << "\033[1A\r\033[K";
}
