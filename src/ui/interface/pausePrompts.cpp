// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file pausePrompts.cpp
 * @brief Resize-aware prompts that wait for user acknowledgement.
 */

module isocmd.ui.interface.pausePrompts;

import std;
import isocmd.ui.cli.resizeChannel;
import isocmd.platform.posix;
import isocmd.input.lineEditor.lineEditor;
import isocmd.input.terminalControl;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.cli.termSize;
import isocmd.ui.display.themes;

namespace {

	using PauseWake = ResizeChannel<ResizeOwner::Pause>;

	/**
	 * @brief Restores std::cout to a usable state after a transient write
	 *        error and releases the terminal from potentially incomplete
	 *        synchronized-update or rendering state.
	 */
	void recoverCoutIfNeeded() {

		if (std::cout.good()) return;

		std::cout.clear();
		std::cout << "\033[?2026l"
		          << "\033[0m"
		          << "\033[r"
		          << "\033[?7h"
		          << "\033[?25h"
		          << std::flush;

	}

	/**
	 * @brief scope guard to safely configure and restore terminal raw mode settings.
	 */
	struct TerminalGuard {
		posix::termios saved{};
		bool active = false;

		/**
		 * @brief Initialize an inactive guard for terminal input attributes.
		 */
		TerminalGuard() = default;

		/**
		 * @brief Save the current terminal attributes and enable single-key input.
		 */
		bool activate() {

			if (posix::tcgetattr(posix::kSTDIN_FILENO, &saved) < 0) return false;

			posix::termios raw = saved;
			raw.c_lflag &= ~(posix::kICANON | posix::kECHO);
			raw.c_cc[posix::kVMIN]  = 1;
			raw.c_cc[posix::kVTIME] = 0;

			if (posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSAFLUSH, &raw) < 0) return false;

			active = true;
			return true;

		}

		/**
		 * @brief Restore terminal attributes when activation succeeded.
		 */
		~TerminalGuard() {

			if (active) {
				posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSAFLUSH, &saved);
			}

		}
	};

	/**
	 * @brief scope guard to manage SIGWINCH signal blocking and action handlers.
	 */
	struct SigwinchGuard {
		posix::sigset_t old_mask{};
		bool mask_active = false;
		bool action_active = false;

		/**
		 * @brief Initialize an inactive guard for the pause prompt's signal mask.
		 */
		SigwinchGuard() = default;

		/**
		 * @brief Save the current signal mask and install the pause resize handler.
		 */
		bool activate() {

			posix::sigset_t block;
			posix::sigemptyset(&block);
			posix::sigaddset(&block, posix::kSIGWINCH);

			if (posix::sigprocmask(posix::kSIG_BLOCK, &block, &old_mask) < 0) return false;

			mask_active = true;

			action_active = PauseWake::start();
			return action_active;

		}

		/**
		 * @brief Restore the previous resize action and signal mask.
		 */
		~SigwinchGuard() {

			if (action_active)
				PauseWake::stop();

			if (mask_active)
				posix::sigprocmask(posix::kSIG_SETMASK, &old_mask, nullptr);

		}

		/**
		 * @brief Return the signal mask to use during the interruptible input wait.
		 */
		posix::sigset_t getOldMask() const { return old_mask; }
	};

	/**
	 * @brief Synchronizes the line editor's screen dimensions with the current terminal size.
	 */
	void syncLineEditorScreenSize() {

		const TermSize sz = terminalSize();
		if (sz.cols != 0 && sz.rows != 0) {
			editorSetScreenSize(
				static_cast<int>(sz.rows),
				static_cast<int>(sz.cols)
			);
		}

	}

	/**
	 * @brief Draws the prompt layout inside a synchronized output block and flushes stdout.
	 *
	 * @param prompt      Prompt text rendered after a leading newline.
	 * @param repaint     Optional callback invoked before the prompt to redraw preceding content.
	 * @param clearScreen When true, emits ANSI cursor-home and scrollback/screen clear sequences
	 *                    before redrawing.
	 */
	void renderPromptFrame(const std::string& prompt,
		const std::function<void()>& repaint,
		bool clearScreen) {

		syncLineEditorScreenSize();
		{
			SyncOutput sync;
			if (clearScreen) {
				std::cout << "\033[H\033[2J\033[3J";
			}
			if (repaint) repaint();
			std::cout << "\n"
			          << color
			          << prompt
			          << UI::Palette::BoldReset;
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

		if (r < 0) return (posix::error() == posix::kEINTR) ? -1 : 0;

		if (fds[1].revents & posix::kPOLLIN) return -1;

		if (fds[0].revents & (posix::kPOLLERR | posix::kPOLLHUP | posix::kPOLLNVAL)) return 0;

		if (!(fds[0].revents & posix::kPOLLIN)) return -1;

		const posix::ssize_t n = posix::read(posix::kSTDIN_FILENO, &outCh, 1);
		if (n < 0) return (posix::error() == posix::kEINTR) ? -1 : 0;

		return (n == 0) ? 0 : 1;

	}

	/**
	 * @brief Core implementation of the "press Enter to continue" prompt.
	 *
	 * Switches the terminal to raw mode (disabling canonical buffering and echo)
	 * so that special keys such as Enter, Esc, and Ctrl+D are caught immediately.
	 * Resize events trigger a full redraw using escape sequences (\033[H\033[2J\033[3J)
	 * wrapped in synchronized updates (SyncOutput) to prevent flicker. SIGWINCH
	 * signals wake ppoll() through a nonblocking pipe even when delivered to another thread.
	 *
	 * @param prompt  Text to display after a leading newline.
	 * @param repaint Optional callback function to redraw content preceding the prompt. May be empty.
	 */
	void pressEnterToImpl(const std::string& prompt,
		const std::function<void()>& repaint) {

		enable_ctrl_d();
		recoverCoutIfNeeded();

		SigwinchGuard sigGuard;
		TerminalGuard termGuard;

		if (!termGuard.activate()) return;

		if (!sigGuard.activate()) return;

		posix::sigset_t waitMask = sigGuard.getOldMask();
		posix::sigdelset(&waitMask, posix::kSIGWINCH);

		renderPromptFrame(prompt, repaint, false);
		SyncOutput::commitPending();

		bool done = false;
		while (!done) {
			recoverCoutIfNeeded();

			if (PauseWake::drain()) {
				renderPromptFrame(prompt, repaint, true);
			}

			char ch = '\0';
			const int status = pollAndReadKey(waitMask, ch);
			if (status < 0) continue;
			if (status == 0 || isDismissKey(ch)) {
				done = true;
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

/**
 * @brief Shows a continuation prompt and repaints caller content on resize.
 */
void pressEnterToContinueWithRepaint(const std::function<void()>& repaint) {

	pressEnterToImpl("\u21B5 to continue...", repaint);

}
