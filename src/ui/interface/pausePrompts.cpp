// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.platform.posix;
import isocmd.input.lineEditor.lineEditor;
import isocmd.input.terminalControl;
import isocmd.ui.interface.pausePrompts;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.cli.termSize;
import isocmd.ui.display.themes;

// Declarations used only by this file (moved out of the module interface).
void pressEnterToWithRepaint(const std::string& prompt,
                             const std::function<void()>& repaint);

namespace {

	/** @brief Set to 1 by the SIGWINCH handler; checked on the main loop. */
	volatile std::sig_atomic_t g_winch = 0;

	/** @brief SIGWINCH handler: just flags that the terminal was resized. */
	void handle_winch(int) {

		g_winch = 1;

	}

	/**
	 * @brief Restores std::cout to a usable state after a transient write
	 *        error and releases the terminal from potentially incomplete
	 *        synchronized-update or rendering state.
	 */
	void recoverCoutIfNeeded() {

		if (std::cout.good())
		    return;

		std::cout.clear();
		std::cout << "\033[?2026l"
		          << "\033[0m"
		          << "\033[r"
		          << "\033[?7h"
		          << "\033[?25h"
		          << std::flush;

	}

	/// scope guard to safely configure and restore terminal raw mode settings.
	struct TerminalGuard {
		posix::termios saved{};
		bool active = false;

		TerminalGuard() = default;

		bool activate() {

			if (posix::tcgetattr(posix::kSTDIN_FILENO, &saved) < 0)
			    return false;

			posix::termios raw = saved;
			raw.c_lflag &= ~(posix::kICANON | posix::kECHO);
			raw.c_cc[posix::kVMIN]  = 1;
			raw.c_cc[posix::kVTIME] = 0;

			if (posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSAFLUSH, &raw) < 0)
			    return false;

			active = true;
			return true;

		}

		~TerminalGuard() {

			if (active) {
				posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSAFLUSH, &saved);
			}

		}

		bool ok() const {

			return active;

		}
	};

	/// scope guard to manage SIGWINCH signal blocking and action handlers.
	struct SigwinchGuard {
		posix::SignalAction old_sa{};
		posix::sigset_t old_mask{};
		bool mask_active = false;
		bool action_active = false;

		SigwinchGuard() = default;

		bool activate(void (*handler)(int)) {

			posix::sigset_t block;
			posix::sigemptyset(&block);
			posix::sigaddset(&block, posix::kSIGWINCH);

			if (posix::sigprocmask(posix::kSIG_BLOCK, &block, &old_mask) < 0)
			    return false;

			mask_active = true;

			posix::SignalAction sa{};
			posix::signalHandler(sa) = handler;
			posix::sigemptyset(&sa.sa_mask);
			sa.sa_flags = 0;

			if (posix::sigaction(posix::kSIGWINCH, &sa, &old_sa) < 0)
			    return false;

			action_active = true;
			return true;

		}

		~SigwinchGuard() {

			if (action_active)
			    posix::sigaction(posix::kSIGWINCH, &old_sa, nullptr);

			if (mask_active)
			    posix::sigprocmask(posix::kSIG_SETMASK, &old_mask, nullptr);

		}

		bool ok() const {

			return action_active;

		}

		posix::sigset_t getOldMask() const {

			return old_mask;

		}
	};

	/// Synchronizes the line editor's screen dimensions with the current terminal size.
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
	                             const std::function<void()>* repaint,
	                             bool clearScreen) {

		syncLineEditorScreenSize();
		{
			SyncOutput sync;
			if (clearScreen) {
				std::cout << "\033[H\033[2J\033[3J";
			}
			if (repaint && *repaint) {
				(*repaint)();
			}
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
	bool isDismissKey(char ch) {

		return ch == '\n' || ch == '\r' || ch == 4 || ch == 27;

	}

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

		posix::pollfd pfd{posix::kSTDIN_FILENO, posix::kPOLLIN, 0};
		const int r = posix::ppoll(&pfd, 1, nullptr, &waitMask);

		if (r < 0) {
			return (posix::error() == posix::kEINTR) ? -1 : 0;
		}

		if (pfd.revents & (posix::kPOLLERR | posix::kPOLLHUP | posix::kPOLLNVAL)) {
			return 0;
		}

		if (!(pfd.revents & posix::kPOLLIN)) {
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
	 * Resize events trigger a full redraw using escape sequences (\033[H\033[2J\033[3J)
	 * wrapped in synchronized updates (SyncOutput) to prevent flicker. SIGWINCH
	 * signals are safely handled without race conditions using atomic unmasking via ppoll().
	 *
	 * @param prompt  Text to display after a leading newline.
	 * @param repaint Optional callback function to redraw content preceding the prompt. May be null.
	 */
	void pressEnterToImpl(const std::string& prompt,
	                      const std::function<void()>* repaint) {

		enable_ctrl_d();
		recoverCoutIfNeeded();

		SigwinchGuard sigGuard;
		TerminalGuard termGuard;

		if (!termGuard.activate()) {
			return;
		}

		if (!sigGuard.activate(handle_winch)) {
			return;
		}

		// SIGWINCH is now blocked, so resetting the flag is race-free.
		g_winch = 0;

		posix::sigset_t waitMask = sigGuard.getOldMask();
		posix::sigdelset(&waitMask, posix::kSIGWINCH);

		renderPromptFrame(prompt, repaint, false);
		SyncOutput::commitPending();

		bool done = false;
		while (!done) {
			recoverCoutIfNeeded();

			if (g_winch) {
				g_winch = 0;
				renderPromptFrame(prompt, repaint, true);
			}

			char ch = '\0';
			const int status = pollAndReadKey(waitMask, ch);
			if (status < 0) {
				continue;
			}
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
 * @brief Waits for Enter, Esc or Ctrl+D, redrawing the caller's content
 *        on resize.
 *
 * @param prompt  Text to show after the leading newline.
 * @param repaint Callback that redraws everything printed before the prompt.
 */
void pressEnterToWithRepaint(const std::string& prompt,
                             const std::function<void()>& repaint) {

	pressEnterToImpl(prompt, &repaint);

}

/// Shows a retry prompt and repaints caller content on resize.
void pressEnterToTryWithRepaint(const std::function<void()>& repaint) {

	pressEnterToWithRepaint("\u21B5 to try again...", repaint);

}

/// Shows a return prompt and repaints caller content on resize.
void pressEnterToReturnWithRepaint(const std::function<void()>& repaint) {

	pressEnterToWithRepaint("\u21B5 to return...", repaint);

}

/// Shows a continuation prompt and repaints caller content on resize.
void pressEnterToContinueWithRepaint(const std::function<void()>& repaint) {

	pressEnterToWithRepaint("\u21B5 to continue...", repaint);

}
