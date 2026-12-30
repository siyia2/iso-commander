// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file driver.cpp
 * @brief Exercises the standalone native line editor through a parent-controlled PTY.
 */

import std;
import isocmd.backend.platform.posix;
import isocmd.frontend.util.editor.lineEditor;

#include "../common/terminalDiagnostics.h"
#include "../common/failureReport.h"

namespace {
	using namespace std::chrono;

	/**
	 * @brief Report an unmet native editor assertion.
	 */
	void check(bool ok, const char* message, std::source_location where = std::source_location::current()) {
		if (!ok) {
			throw std::runtime_error(std::format("{}:{}: {}", where.file_name(), where.line(), message));
		}
	}
	using Line = std::optional<std::string>;
	int ticks = 0, listings = 0, resizeTicks = 0;
	volatile std::sig_atomic_t resizeWriteFd = -1;
	int eventResizeTicks = 0;
	volatile std::sig_atomic_t ordinaryWinchCalls = 0, ordinaryWinchMask = 0;

	/**
	 * @brief Provide a pre-existing resize handler for preservation tests.
	 */
	void previousWinch(int) {
		const int saved = posix::error();
		ordinaryWinchCalls = ordinaryWinchCalls + 1;
		posix::sigset_t mask{};
		ordinaryWinchMask = posix::sigprocmask(posix::kSIG_SETMASK, nullptr, &mask) == 0 &&
			posix::sigismember(&mask, posix::kSIGUSR1) == 1;
		posix::error() = saved;
	}

	/**
	 * @brief Provide a three-argument resize handler for signal restoration tests.
	 */
	void previousWinchInfo(int sig, posix::siginfo_t*, void*) { previousWinch(sig); }

	/**
	 * @brief Verify that the editor detects size changes without a usable wake signal.
	 */
	int checkResizeFallback() {
		check(editorResizeHook && editorResizeWakeFd == -1, "ordinary prompt has resize polling fallback");
		editorStartupHook = nullptr;
		return 0;
	}

	/**
	 * @brief Check that the editor preserves a caller-owned resize handler.
	 */
	int checkCustomResizeSetup() {
		checkResizeFallback();
		check(std::raise(posix::kSIGWINCH) == 0 && std::raise(posix::kSIGWINCH) == 0, "raise custom resize signal");
		return 0;
	}

	/**
	 * @brief Verify the wake descriptor installed for an ordinary editor session.
	 */
	int checkOrdinaryResizeSetup() {
		check(editorResizeHook && editorResizeWakeFd >= 0, "ordinary prompt has a resize wake pipe");
		editorStartupHook = nullptr;
		return 0;
	}

	/**
	 * @brief Writes a notification from the signal handler, just like the list watcher.
	 */
	void notifyResize(int) {
		const int saved = posix::error();
		const char byte = 1;
		const posix::ssize_t result = posix::write(resizeWriteFd, &byte, 1);
		(void)result;
		posix::error() = saved;
	}

	/**
	 * @brief Records a signal-driven resize on the editor thread.
	 */
	void eventResizeHook() {
		++eventResizeTicks;
		std::puts("EVENT-RESIZE-HOOK");
		std::fflush(posix::outputStream());
	}

	/**
	 * @brief Run the native editor's test event callback.
	 */
	int hook() { if (++ticks == 2) { std::fputs("IDLE-HOOK\n", posix::outputStream()); std::fflush(posix::outputStream()); } return 0; }

	/**
	 * @brief Signals that the independent resize callback is running without input.
	 */
	void resizeHook() {
		if (++resizeTicks == 3) {
			std::fputs("RESIZE-HOOK\n", posix::outputStream());
			std::fflush(posix::outputStream());
		}
	}

	/**
	 * @brief Insert the fixture text before the first input event.
	 */
	int prefill() { editorInsertText("prefill"); editorStartupHook = nullptr; return 0; }

	/**
	 * @brief Raise an exception from an editor hook to exercise unwinding.
	 */
	int throwHook() { throw std::runtime_error("intentional unwind"); }

	/**
	 * @brief Simulate an application key binding in the standalone editor.
	 */
	int hotkey(int, int) { editorReplaceLine("page-command"); return editorSubmit(1, '\n'); }

	/**
	 * @brief Read editor input through the test's custom byte reader.
	 */
	int customGetc(std::FILE* stream) { return editorReadByte(stream); }

	/**
	 * @brief Supply deterministic completion candidates for the active word.
	 */
	std::vector<std::string> complete(std::string_view text, int, int) {
		editorCompletionHandled = 1;
		editorCompletionAppendCharacter = ' ';
		std::vector<std::string> values;
		for (std::string_view v : {"alpha", "alpine", "beta"}) {
			if (v.starts_with(text)) {
				values.emplace_back(v);
			}
		}
		return editorCompletionMatches(std::move(values));
	}

	/**
	 * @brief Invoke completion through the test's Tab binding.
	 */
	int tab(int, int) { return editorCompleteInternal(editorLastCommand == tab ? '?' : '!'); }

	/**
	 * @brief Capture the completion listing requested by the editor.
	 */
	void listing(std::vector<std::string> matches, int n, int longest) {
		check(n == 2 && longest == 6, "completion count");
		check(matches == std::vector<std::string>{"alp", "alpha", "alpine"}, "completion list format");
		++listings;
		// The parent interleaves ordinary typeahead and the CPR response.
		if (listings == 1) {
			check(editorQueryCursorRow() == 7, "cursor row");
		}
	}

	/**
	 * @brief Compares terminal flags, control characters and speeds with the baseline.
	 */
	void terminalMatches(const posix::termios& before) {
		posix::termios after{};
		check(posix::tcgetattr(0, &after) == 0, "tcgetattr after");
		check(before.c_iflag == after.c_iflag && before.c_oflag == after.c_oflag && before.c_cflag == after.c_cflag && before.c_lflag == after.c_lflag && std::memcmp(before.c_cc, after.c_cc, posix::kNCCS) == 0 && posix::cfgetispeed(&before) == posix::cfgetispeed(&after) && posix::cfgetospeed(&before) == posix::cfgetospeed(&after), "terminal restoration");
	}

	/**
	 * @brief Read an edited line and compare it with the expected result.
	 */
	void readExpected(const char* prompt, std::string_view expected, const posix::termios& before) {
		Line result = editLine(prompt);
		check(result && std::string_view(*result) == expected, prompt);
		check(!editorLineBuffer && !editorPrompt && editorBufferEnd == 0 && editorCursor == 0, "session cleanup");
		terminalMatches(before);
	}

	/**
	 * @brief Checks default bindings, completion matching and idle callbacks.
	 */
	void testDefaultBindings(const posix::termios& before) {
		editorEventHook = hook;
		// The constinit binding tables make defaults available on the first lookup.
		check(editorKeySequenceHandler("A") == editorInsertKey, "default printable binding");
		check(editorKeySequenceHandler("\t") == editorComplete, "default Tab binding");
		check(editorKeySequenceHandler("\033OA") == editorPreviousHistory, "SS3 alias");
		check(editorKeySequenceHandler("\033[1~") == editorKeySequenceHandler("\033[H"), "Home alias");
		check(editorBindKey(-1, hotkey) == -1 && editorBindKey(256, hotkey) == -1, "byte range");
		check(editorCompletionMatches({}).empty(), "empty matches");
		check(editorCompletionMatches({"beta", "beta"}) == std::vector<std::string>{"beta"}, "deduplicate match");
		check(editorCompletionMatches({"alpine", "alpha", "alpha"}) == std::vector<std::string>{"alp", "alpha", "alpine"}, "sorted common prefix");
		check(editorCompletionMatches({"disc2", "disc", "disc1"}).front() == "disc", "first candidate is the prefix");
		check(editorCompletionMatches({"β/ê", "β/é", "β/è"}).front() == "β/", "preserve complete UTF-8 prefix");
		check(editorCompletionMatches({"é", "ê"}).front().empty(), "UTF-8 prefix boundary");
		readExpected("EDIT> ", "abXcdef", before);
		editorEventHook = nullptr;
	}

	/**
	 * @brief Checks polling and event-driven resize callbacks.
	 */
	void testResizeCallbacks(const posix::termios& before) {
		// With no background hook or fallback polling, the resize hook must
		// still wake the editor while stdin remains idle.
		const int savedCatch = editorCatchSigwinch;
		editorCatchSigwinch = 0;
		editorResizeHook = resizeHook;
		readExpected("RESIZE> ", "kept", before);
		check(resizeTicks >= 3, "independent resize hook");
		editorResizeHook = nullptr;
		int wake[2];
		check(posix::pipe2(wake, posix::kO_NONBLOCK | posix::kO_CLOEXEC) == 0, "resize pipe");
		resizeWriteFd = wake[1];
		posix::SignalAction action{}, previous{};
		posix::signalHandler(action) = notifyResize;
		posix::sigemptyset(&action.sa_mask);
		action.sa_flags = posix::kSA_RESTART;
		check(posix::sigaction(posix::kSIGWINCH, &action, &previous) == 0, "resize signal installation");
		editorResizeHook = eventResizeHook;
		editorResizeWakeFd = wake[0];
		readExpected("EVENT-RESIZE> ", "abXc", before);
		check(eventResizeTicks == 1, "resize hook runs only when notified");
		check(posix::sigaction(posix::kSIGWINCH, &previous, nullptr) == 0, "resize signal restoration");
		editorResizeHook = nullptr;
		editorResizeWakeFd = -1;
		resizeWriteFd = -1;
		posix::close(wake[0]);
		posix::close(wake[1]);
		editorCatchSigwinch = savedCatch;
	}

	/**
	 * @brief Checks ordinary prompt resizing, blocked signals and restoration.
	 */
	void testOrdinaryResize(const posix::termios& before) {
		posix::SignalAction ordinaryAction{}, oldOrdinary{}, afterOrdinary{};
		posix::signalHandler(ordinaryAction) = posix::defaultSignal();
		posix::sigemptyset(&ordinaryAction.sa_mask);
		check(posix::sigaction(posix::kSIGWINCH, &ordinaryAction, &oldOrdinary) == 0, "install default resize disposition");
		editorStartupHook = checkOrdinaryResizeSetup;
		readExpected("ORDINARY-RESIZE> ", "abXc", before);
		check(!editorResizeHook && editorResizeWakeFd == -1, "ordinary resize hook restoration");
		check(posix::sigaction(posix::kSIGWINCH, nullptr, &afterOrdinary) == 0 &&
				posix::signalHandler(afterOrdinary) == posix::defaultSignal(), "ordinary signal restoration");
		// Inherited signal masks must not disable idle resizing or be changed
		// by the editor. The next unblocked prompt must use its wake pipe again.
		posix::sigset_t blocked{}, savedMask{}, afterMask{};
		posix::sigemptyset(&blocked);
		posix::sigaddset(&blocked, posix::kSIGWINCH);
		check(posix::sigprocmask(posix::kSIG_BLOCK, &blocked, &savedMask) == 0, "block resize signal");
		editorStartupHook = checkResizeFallback;
		readExpected("BLOCKED-RESIZE> ", "abXc", before);
		check(posix::sigprocmask(posix::kSIG_SETMASK, nullptr, &afterMask) == 0 &&
				posix::sigismember(&afterMask, posix::kSIGWINCH) == 1, "blocked signal mask preserved");
		check(!editorResizeHook && editorResizeWakeFd == -1, "blocked resize hook restoration");
		check(posix::sigaction(posix::kSIGWINCH, nullptr, &afterOrdinary) == 0 &&
				posix::signalHandler(afterOrdinary) == posix::defaultSignal(), "blocked signal disposition preserved");
		check(posix::sigprocmask(posix::kSIG_SETMASK, &savedMask, nullptr) == 0, "restore signal mask");
		editorStartupHook = checkOrdinaryResizeSetup;
		readExpected("RESUMED-RESIZE> ", "abXc", before);
		check(!editorResizeHook && editorResizeWakeFd == -1, "resumed resize hook restoration");
		check(posix::sigaction(posix::kSIGWINCH, &oldOrdinary, nullptr) == 0, "restore previous resize handler");
	}

	/**
	 * @brief Checks that custom handler flags and masks remain kernel-managed.
	 */
	void testCustomResize(const posix::termios& before) {
		posix::SignalAction action{}, previous{}, after{};
		posix::signalAction(action) = previousWinchInfo;
		action.sa_flags = posix::kSA_SIGINFO | posix::kSA_RESTART;
		posix::sigemptyset(&action.sa_mask);
		posix::sigaddset(&action.sa_mask, posix::kSIGUSR1);
		check(posix::sigaction(posix::kSIGWINCH, &action, &previous) == 0, "install custom resize handler");
		ordinaryWinchCalls = 0;
		ordinaryWinchMask = 0;
		editorStartupHook = checkCustomResizeSetup;
		readExpected("CUSTOM-RESIZE> ", "abXc", before);
		check(ordinaryWinchCalls >= 2 && ordinaryWinchMask, "custom handler calls and mask preserved");
		check(posix::sigaction(posix::kSIGWINCH, nullptr, &after) == 0 &&
				posix::signalAction(after) == previousWinchInfo && (after.sa_flags & action.sa_flags) == action.sa_flags &&
				posix::sigismember(&after.sa_mask, posix::kSIGUSR1) == 1, "custom signal action preserved");
		posix::signalHandler(action) = previousWinch;
		action.sa_flags = posix::kSA_RESETHAND;
		check(posix::sigaction(posix::kSIGWINCH, &action, nullptr) == 0, "install one-shot resize handler");
		ordinaryWinchCalls = 0;
		ordinaryWinchMask = 0;
		editorStartupHook = checkCustomResizeSetup;
		readExpected("ONESHOT-RESIZE> ", "abXc", before);
		check(ordinaryWinchCalls == 1 && ordinaryWinchMask, "one-shot handler invoked once with its mask");
		check(posix::sigaction(posix::kSIGWINCH, nullptr, &after) == 0 &&
				posix::signalHandler(after) == posix::defaultSignal(), "one-shot handler remains reset");
		editorStartupHook = checkOrdinaryResizeSetup;
		readExpected("RESET-RESIZE> ", "abXc", before);
		check(posix::sigaction(posix::kSIGWINCH, &previous, nullptr) == 0, "restore custom resize handler");
	}

	/**
	 * @brief Checks that ignored resize signals remain ignored while the editor repaints.
	 */
	void testIgnoredResize(const posix::termios& before) {
		posix::SignalAction action{}, previous{}, after{};
		posix::signalHandler(action) = posix::ignoreSignal();
		posix::sigemptyset(&action.sa_mask);
		check(posix::sigaction(posix::kSIGWINCH, &action, &previous) == 0, "ignore resize signal");
		editorStartupHook = checkResizeFallback;
		readExpected("IGNORED-RESIZE> ", "abXc", before);
		check(posix::sigaction(posix::kSIGWINCH, nullptr, &after) == 0 &&
				posix::signalHandler(after) == posix::ignoreSignal(), "ignored signal disposition preserved");
		check(posix::sigaction(posix::kSIGWINCH, &previous, nullptr) == 0, "restore ignored resize disposition");
	}

	/**
	 * @brief Checks UTF-8 input, custom byte bindings and bracketed paste.
	 */
	void testBasicEditing(const posix::termios& before) {
		readExpected("UTF8> ", "aΩz", before);
		readExpected("EMPTY> ", "", before);
		readExpected("BAD-CSI> ", "keep", before);
		readExpected("BAD-SS3> ", "aXb", before);
		readExpected("BAD-UTF8> ", "aΩ", before);
		editorBindKey('X', hotkey);
		readExpected("BYTE-HOTKEY> ", "page-command", before);
		check(editorKeySequenceHandler("X") == hotkey, "session entry preserves custom binding");
		editorBindKey('X', editorInsertKey);
		readExpected("BYTE-RESTORE> ", "X", before);
		readExpected("PASTE> ", "a\nP?R/\n"+std::string(5000, 'b'), before);
	}

	/**
	 * @brief Checks history navigation, edits and draft restoration.
	 */
	void testHistory(const posix::termios& before) {
		editorAddHistory("one");
		editorAddHistory("two");
		check(editorHistoryList().size() == 2 && std::string_view(editorHistoryList()[0]) == "one", "history storage");
		readExpected("HISTORY> ", "draft", before);
		readExpected("OLDER> ", "one", before);
		readExpected("NEWER> ", "two", before);
		// Editing a recalled entry, then navigating away, updates history.
		readExpected("HISTORY-DELETE> ", "valid", before);
		check(editorHistoryList() == std::vector<std::string>{"one", ""}, "cleared history entry retained for persistence");
		readExpected("HISTORY-EDIT> ", "valid", before);
		check(editorHistoryList() == std::vector<std::string>{"edited", ""}, "edited older history entry retained");
		// Submitting a recalled entry directly must preserve its original value.
		readExpected("HISTORY-DIRECT> ", "replacement", before);
		check(editorHistoryList() == std::vector<std::string>{"edited", ""}, "direct submission does not overwrite history");
		readExpected("HISTORY-REVISIT> ", "temporary", before);
		check(editorHistoryList() == std::vector<std::string>{"edited", ""}, "revisited submitted entry preserves original");
		readExpected("HISTORY-MULTIPLE> ", "draft", before);
		check(editorHistoryList() == std::vector<std::string>{"first edit", "second edit"}, "multiple history edits and draft restoration");
	}

	/**
	 * @brief Checks supported and removed editing commands.
	 */
	void testEditingCommands(const posix::termios& before) {
		check(!editorKeySequenceHandler("\022"), "Ctrl+R unbound");
		for (std::string_view key : {"\001", "\002", "\005", "\006", "\016", "\020", "\031", "\027", "\037", "\024", "\032",
		         "\033b", "\033f", "\033d", "\033\177", "\033[1;5D", "\033[1;5C",
		         "\033[1;2D", "\033[1;2C", "\033[1;2H", "\033[1;2F", "\033[1;6D", "\033[1;6C"}) {
			check(!editorKeySequenceHandler(key), "removed editing command unbound");
		}
		readExpected("UNBOUND> ", "abXcd", before);
		check(!editorKeySequenceHandler(std::string_view("\0", 1)), "Ctrl+Space unbound");
		check(editorBindKeySequence("\033[1;5D", hotkey) == -1 &&
				!editorKeySequenceHandler("\033[1;5D"), "unsupported sequence cannot be added");
		check(editorKeySequenceHandler("\007") != nullptr, "Ctrl+G bound");
		readExpected("CTRL-G-EVEN> ", "abXcd", before);
		readExpected("CTRL-G-ODD> ", "abXcde", before);
		readExpected("CTRL-G-UTF8> ", "界😀Xabz", before);
		readExpected("CTRL-G-ONE> ", "XΩ", before);
		readExpected("CTRL-G-EMPTY> ", "X", before);
		readExpected("CTRL-U-MIDDLE> ", "Xcd", before);
		readExpected("CTRL-U-END> ", "", before);
		readExpected("CTRL-U-UTF8> ", "Ωz", before);
		readExpected("CTRL-U-HOME> ", "abcd", before);
		check(editorKeySequenceHandler("\013") != nullptr, "Ctrl+K bound");
		readExpected("CTRL-K-MIDDLE> ", "abX", before);
		readExpected("CTRL-K-HOME> ", "", before);
		readExpected("CTRL-K-UTF8> ", "é界X", before);
		readExpected("CTRL-K-END> ", "abcd", before);
		readExpected("CTRL-K-EMPTY> ", "", before);
		readExpected("DELETE> ", "acd", before);
		readExpected("CTRL-D-DELETE> ", "acd", before);
		readExpected("UTF8-BACKSPACE> ", "a界", before);
		readExpected("UTF8-DELETE> ", "a界", before);
		readExpected("CLEAR-SCREEN> ", "oldnew", before);
	}

	int redrawCount = 0;

	/**
	 * @brief Count redisplay requests while exercising the custom renderer.
	 */
	void countedRedisplay() { ++redrawCount; editorRedisplay(); }

	/**
	 * @brief Run a custom command that leaves the text unchanged.
	 */
	int unchangedCustomCommand(int, int) { return 0; }

	/**
	 * @brief No-op built-ins skip redisplay; callbacks and changed history still repaint.
	 */
	void testRedrawSuppression(const posix::termios& before) {
		editorRedisplayHook = countedRedisplay;
		editorBindKey('\002', unchangedCustomCommand);
		editorCompletionHook = [](std::string_view, int, int) {
			editorCompletionHandled = 1;
			return std::vector<std::string>{};
		};
		redrawCount = 0;
		readExpected("REDRAW> ", "a", before);
		// Initial, insertion, left/right, custom binding, clear and completion.
		check(redrawCount == 7, "only state-changing built-ins redraw");
		editorCompletionHook = nullptr;
		editorBindKey('\002', nullptr);
		editorClearHistory();
		editorAddHistory("old"); editorAddHistory("new");
		redrawCount = 0;
		readExpected("REDRAW-HISTORY> ", "old", before);
		check(redrawCount == 3, "same-length history changes redraw; boundary does not");
		editorClearHistory();
		editorRedisplayHook = editorRedisplay;
	}

	/**
	 * @brief Checks prefilled input and custom escape sequence bindings.
	 */
	void testCustomBindings(const posix::termios& before) {
		editorStartupHook = prefill;
		readExpected("PREFILL> ", "prefill!", before);
		editorBindKeySequence("\033[5~", hotkey);
		check(editorKeySequenceHandler("\033[5~") == hotkey, "key lookup");
		readExpected("HOTKEY> ", "page-command", before);
		editorBindKeySequence("\033", hotkey);
		readExpected("ESC> ", "page-command", before);
	}

	/**
	 * @brief Checks custom and filesystem completion.
	 */
	void testCompletion(const posix::termios& before) {
		editorCompletionHook = complete;
		editorCompletionDisplayHook = listing;
		editorBindKey('\t', tab);
		readExpected("COMPLETE> ", "alpha ", before);
		check(listings == 1, "listing count");
		editorCompletionHook = nullptr;
		editorCompletionDisplayHook = nullptr;
		editorBindKey('\t', editorComplete);
		readExpected("FILE> ", "folder name/", before);
		readExpected("REGULAR> ", "regular.txt ", before);
		readExpected("SEMICOLON> ", "first;regular.txt ", before);
		readExpected("HIDDEN> ", ".hidden ", before);
		readExpected("PARENT> ", "../", before);
		readExpected("NESTED-PARENT> ", "folder name/../", before);
		readExpected("HOME-PARENT> ", "~/../", before);
		readExpected("SYMLINK> ", "linked folder/", before);
		readExpected("AMBIGUOUS> ", "shared-", before);
		readExpected("MISSING> ", "missing/path", before);
		readExpected("HOME> ", "~/folder name/", before);
	}

	/**
	 * @brief Checks custom input, EOF, exception cleanup and history clearing.
	 */
	void testSessionCleanup(const posix::termios& before) {
		editorInputReader = customGetc;
		readExpected("CUSTOM> ", "ok", before);
		editorInputReader = editorReadByte;
		Line eof = editLine("EOF> ");
		check(!eof, "Ctrl+D");
		terminalMatches(before);
		editorStartupHook = throwHook;
		bool caught = false;
		try { Line unused = editLine("THROW> "); } catch (const std::runtime_error&) { caught = true; }
		check(caught && !editorLineBuffer, "exception cleanup");
		check(!editorResizeHook && editorResizeWakeFd == -1, "exception resize restoration");
		terminalMatches(before);
		editorStartupHook = nullptr;
		editorClearHistory();
		check(editorHistoryList().empty(), "clear history");
	}

	/**
	 * @brief Checks editing results and terminal restoration inside the PTY child.
	 */
	int child() {
		posix::alarm(20);
		try {
			editorInitializeLocale();
			std::mbstate_t state{};
			wchar_t glyph{};
			check(std::mbrtowc(&glyph, "↵", 3, &state) == 3 && posix::wcwidth(glyph) == 1, "UTF-8 prompt character width");
			posix::termios before{};
			check(posix::tcgetattr(0, &before) == 0, "tcgetattr before");
			testDefaultBindings(before);
			testResizeCallbacks(before);
			testOrdinaryResize(before);
			testCustomResize(before);
			testIgnoredResize(before);
			testBasicEditing(before);
			testHistory(before);
			testEditingCommands(before);
			testRedrawSuppression(before);
			testCustomBindings(before);
			testCompletion(before);
			testSessionCleanup(before);
			std::puts("NATIVE-EDITOR-PASS");
			return 0;
		} catch (const std::exception& e) { std::cerr << isocmd_tests::failureReport("native editor", e.what());
			return 1;
		}
	}

	/**
	 * @brief Owns the child process and PTY and drives the fixture prompts.
	 */
	struct Parent {
		int fd = -1;
		posix::pid_t pid = -1;
		std::string output;
		std::size_t offset = 0;

		/**
		 * @brief Release the child and terminal resources owned by the parent fixture.
		 */
		~Parent() {
			if (pid > 0) {
				posix::kill(pid, posix::kSIGKILL);
				posix::waitpid(pid, nullptr, 0);
			}
			if (fd >= 0) {
				posix::close(fd);
			}
		}

		/**
		 * @brief Wait for the expected terminal event or child output.
		 */
		void wait(std::string_view marker) {
			const auto limit = steady_clock::now() + seconds(5);
			while (true) {
				auto pos = output.find(marker, offset);
				if (pos != std::string::npos) { offset = pos + marker.size(); return; }
				auto ms = duration_cast<milliseconds>(limit - steady_clock::now()).count();
				check(ms > 0, "PTY timeout");
				posix::pollfd p{fd, posix::kPOLLIN, 0};
				int ready = posix::poll(&p, 1, static_cast<int>(ms));
				if (ready < 0 && posix::error() == posix::kEINTR) {
					continue;
				}
				check(ready > 0, "PTY poll");
				char buf[8192];
				posix::ssize_t n = posix::read(fd, buf, sizeof(buf));
				check(n > 0, "PTY closed before marker");
				output.append(buf, static_cast<std::size_t>(n));
			}
		}

		/**
		 * @brief Write simulated keyboard input to the child terminal.
		 */
		void send(std::string_view input) {
			while (!input.empty()) { posix::ssize_t n = posix::write(fd, input.data(), input.size()); if (n < 0 && posix::error() == posix::kEINTR) { continue; } check(n > 0, "PTY write"); input.remove_prefix(static_cast<std::size_t>(n)); }
		}

		/**
		 * @brief Advance the terminal fixture through one input and output exchange.
		 */
		void step(std::string_view marker, std::string_view input) {
			wait(marker);
			send(input);
		}
	};

	/**
	 * @brief Runs a single ordinary prompt with the wake pipe installed.
	 */
	int missedResizeChild(const char* prompt) {
		posix::alarm(15);
		try {
			editorInitializeLocale();
			posix::SignalAction action{};
			posix::signalHandler(action) = posix::defaultSignal();
			posix::sigemptyset(&action.sa_mask);
			check(posix::sigaction(posix::kSIGWINCH, &action, nullptr) == 0, "default resize signal");
			posix::termios before{};
			check(posix::tcgetattr(0, &before) == 0, "initial terminal attributes");
			editorStartupHook = checkOrdinaryResizeSetup;
			readExpected(prompt, "abXc", before);
			std::puts("MISSED-RESIZE-PASS");
			std::fflush(posix::outputStream());
			return 0;
		} catch (const std::exception& e) {
			std::cerr << isocmd_tests::failureReport("missed resize", e.what());
			return 1;
		}
	}

	/**
	 * @brief Apply the requested pseudo-terminal dimensions.
	 */
	void resizeTerminal(int fd, unsigned short cols) {
		posix::winsize size{};
		size.ws_row = 24;
		size.ws_col = cols;
		check(posix::ioctl(fd, posix::kTIOCSWINSZ, &size) == 0, "resize PTY");
	}

	/**
	 * @brief Verify recovery when a terminal-size change has no matching signal.
	 */
	void finishMissedResize(Parent& p, std::string_view prompt) {
		p.wait(std::string(prompt) + "abc\033[K\033[1D");
		p.send("X\n");
		p.wait("MISSED-RESIZE-PASS");
		int status = 0;
		check(posix::waitpid(p.pid, &status, 0) == p.pid, "wait for resize child");
		p.pid = -1;
		check(posix::exited(status) && posix::exitStatus(status) == 0, "resize child result");
	}

	/**
	 * @brief A new session with inherited PTY descriptors has no controlling terminal.
	 */
	void testDetachedResize() {
		Parent p;
		int slave = -1;
		check(posix::openpty(&p.fd, &slave, nullptr, nullptr, nullptr) == 0, "open detached PTY");
		resizeTerminal(p.fd, 80);
		p.pid = posix::fork();
		if (p.pid == 0) {
			posix::close(p.fd);
			if (posix::setsid() < 0) {
				posix::_exit(1);
			}
			for (int fd : {0, 1, 2}) {
				if (posix::dup2(slave, fd) < 0) {
					posix::_exit(1);
				}
			}
			if (slave > 2) {
				posix::close(slave);
			}
			posix::_exit(missedResizeChild("DETACHED-RESIZE> "));
		}
		posix::close(slave);
		check(p.pid > 0, "fork detached PTY child");
		p.step("DETACHED-RESIZE> ", "abc\033[D");
		p.wait("abc\033[K\033[1D");
		resizeTerminal(p.fd, 40);
		finishMissedResize(p, "DETACHED-RESIZE> ");
	}

	/**
	 * @brief Acts as a shell: moves the stopped editor out of the foreground, resizes,
	 * restores its foreground process group and resumes it without SIGWINCH.
	 */
	void resumeAfterResize(posix::pid_t pid, int trigger) {
		char byte{};
		check(posix::read(trigger, &byte, 1) == 1, "job resize trigger");
		check(posix::kill(pid, posix::kSIGSTOP) == 0, "stop editor job");
		int status = 0;
		check(posix::waitpid(pid, &status, posix::kWUNTRACED) == pid && posix::stopped(status), "editor job stopped");
		check(posix::tcsetpgrp(0, posix::getpgrp()) == 0, "shell foreground");
		resizeTerminal(0, 40);
		check(posix::tcsetpgrp(0, pid) == 0, "editor foreground restored");
		check(posix::kill(pid, posix::kSIGCONT) == 0, "resume editor job");
	}

	/**
	 * @brief Coordinate the job-control resize fixture and its child process.
	 */
	int jobResizeSupervisor(int trigger) {
		posix::alarm(18);
		int ready[2];
		if (posix::pipe(ready) != 0) {
			return 1;
		}
		const auto pid = posix::fork();
		if (pid == 0) {
			posix::close(ready[1]);
			posix::close(trigger);
			char byte{};
			if (posix::read(ready[0], &byte, 1) != 1) {
				posix::_exit(1);
			}
			posix::close(ready[0]);
			posix::_exit(missedResizeChild("JOB-RESIZE> "));
		}
		posix::close(ready[0]);
		if (pid < 0) { posix::close(ready[1]); return 1; }
		try {
			posix::SignalAction action{};
			posix::signalHandler(action) = posix::ignoreSignal();
			posix::sigemptyset(&action.sa_mask);
			check(posix::sigaction(posix::kSIGTTOU, &action, nullptr) == 0, "ignore shell SIGTTOU");
			check(posix::setpgid(pid, pid) == 0 && posix::tcsetpgrp(0, pid) == 0, "editor job foreground");
			check(posix::write(ready[1], "x", 1) == 1, "start editor job");
			posix::close(ready[1]);
			resumeAfterResize(pid, trigger);
			int status = 0;
			check(posix::waitpid(pid, &status, 0) == pid, "wait editor job");
			return posix::exited(status) && posix::exitStatus(status) == 0 ? 0 : 1;
		} catch (const std::exception& e) {
			posix::kill(pid, posix::kSIGKILL);
			posix::waitpid(pid, nullptr, 0);
			std::cerr << isocmd_tests::failureReport("editor job control", e.what());
			return 1;
		}
	}

	/**
	 * @brief Verify terminal resize handling across job-control transitions.
	 */
	void testJobResize() {
		Parent p;
		int trigger[2];
		check(posix::pipe(trigger) == 0, "job resize pipe");
		posix::winsize initial{};
		initial.ws_row = 24;
		initial.ws_col = 80;
		p.pid = posix::forkpty(&p.fd, nullptr, nullptr, &initial);
		if (p.pid == 0) {
			posix::close(trigger[1]);
			posix::_exit(jobResizeSupervisor(trigger[0]));
		}
		posix::close(trigger[0]);
		try {
			check(p.pid > 0, "fork job resize supervisor");
			p.step("JOB-RESIZE> ", "abc\033[D");
			p.wait("abc\033[K\033[1D");
			check(posix::write(trigger[1], "x", 1) == 1, "request job resize");
		} catch (...) { posix::close(trigger[1]); throw; }
		posix::close(trigger[1]);
		finishMissedResize(p, "JOB-RESIZE> ");
	}
} // namespace

/**
 * @brief Run the standalone terminal editor tests and return their exit status.
 */
int main() {
	Parent p;
	try {
		testDetachedResize();
		testJobResize();
		p.pid = posix::forkpty(&p.fd, nullptr, nullptr, nullptr);
		check(p.pid >= 0, "forkpty");
		if (p.pid == 0) {
			return child();
		}
		p.wait("EDIT> ");
		p.wait("IDLE-HOOK");
		p.send("abc\033[DX\033[Cdef\n");
		p.wait("RESIZE> ");
		p.wait("RESIZE-HOOK");
		p.send("kept\n");
		p.step("EVENT-RESIZE> ", "abc\033[D");
		p.wait("abc");
		// Leave the prompt idle long enough to expose accidental periodic hooks.
		posix::poll(nullptr, 0, 150);
		check(posix::kill(p.pid, posix::kSIGWINCH) == 0, "signal resize");
		p.wait("EVENT-RESIZE-HOOK");
		posix::poll(nullptr, 0, 150);
		p.send("X\n");
		// Resize twice while the cursor is inside the buffer and stdin is idle.
		for (std::string_view prompt : {"ORDINARY-RESIZE> ", "BLOCKED-RESIZE> ", "RESUMED-RESIZE> ",
		         "CUSTOM-RESIZE> ", "ONESHOT-RESIZE> ", "RESET-RESIZE> ", "IGNORED-RESIZE> "}) {
			p.step(prompt, "abc\033[D");
			p.wait("abc\033[K\033[1D");
			for (unsigned short cols : {40, 100}) {
				posix::winsize size{};
				size.ws_row = 24;
				size.ws_col = cols;
				check(posix::ioctl(p.fd, posix::kTIOCSWINSZ, &size) == 0, "ordinary PTY resize");
				p.wait(std::string(prompt) + "abc\033[K\033[1D");
			}
			p.send("X\n");
		}
		p.step("UTF8> ", "aéΩz\033[D\033[D\177\n");
		p.step("EMPTY> ", "\n");
		p.step("BAD-CSI> ", "keep\033[12;\n");
		p.step("BAD-SS3> ", "ab\033O1;\033[DX\n");
		p.step("BAD-UTF8> ", "a\033[;Ω\n");
		p.step("BYTE-HOTKEY> ", "X");
		p.step("BYTE-RESTORE> ", "X\n");
		p.step("PASTE> ", "\033[200~a\nP?R/\r\n"+std::string(5000, 'b') + "\033[201~\n");
		p.step("HISTORY> ", "draft\033[A\033[A\033[B\033[B\n");
		p.step("OLDER> ", "\033[A\033[A\n");
		p.step("NEWER> ", "\033[A\033[A\033[B\n");
		p.step("HISTORY-DELETE> ", "\033[A\025\033[Bvalid\n");
		p.step("HISTORY-EDIT> ", "\033[A\033[A\025edited\033[B\033[Bvalid\n");
		p.step("HISTORY-DIRECT> ", "\033[A\033[A\025replacement\n");
		p.step("HISTORY-REVISIT> ", "\033[A\033[A\025temporary\033[B\033[A\n");
		p.step("HISTORY-MULTIPLE> ", "draft\033[Asecond edit\033[A\025first edit\033[B\033[B\n");
		p.step("UNBOUND> ", "abcd\033[D\033[D\001\002\005\006\016\020\022\031\027\037\024\033b\033f\033d\033\177\033[1;5D\033[1;2C\033[1;6DX\n");
		p.step("CTRL-G-EVEN> ", "abcd\007X\n");
		p.step("CTRL-G-ODD> ", "abcde\033[H\007X\n");
		p.step("CTRL-G-UTF8> ", "界😀abz\007\007X\n");
		p.step("CTRL-G-ONE> ", "Ω\007X\n");
		p.step("CTRL-G-EMPTY> ", "\007X\n");
		p.step("CTRL-U-MIDDLE> ", "abcd\033[D\033[D\025X\n");
		p.step("CTRL-U-END> ", "abcd\025\n");
		p.step("CTRL-U-UTF8> ", "é界Ωz\033[D\033[D\025\n");
		p.step("CTRL-U-HOME> ", "abcd\033[H\025\n");
		p.step("CTRL-K-MIDDLE> ", "abcd\033[D\033[D\013X\n");
		p.step("CTRL-K-HOME> ", "abcd\033[H\013\n");
		p.step("CTRL-K-UTF8> ", "é界Ωz\033[D\033[D\013X\n");
		p.step("CTRL-K-END> ", "abcd\013\n");
		p.step("CTRL-K-EMPTY> ", "\013\n");
		p.step("DELETE> ", "abcd\033[H\033[C\033[3~\n");
		p.step("CTRL-D-DELETE> ", "abcd\033[H\033[C\004\n");
		p.step("UTF8-BACKSPACE> ", "aΩ界\033[D\177\n");
		p.step("UTF8-DELETE> ", "aΩ界\033[H\033[C\033[3~\n");
		p.step("CLEAR-SCREEN> ", "old\014new\n");
		p.step("REDRAW> ", "\033[H\033[D\033[F\177\033[3~\025\013\022a\033[C\033[F\013\033[D\033[H\033[C\002\f\t\n");
		p.step("REDRAW-HISTORY> ", "\033[A\033[A\033[A\033[C\n");
		p.step("PREFILL> ", "!\n");
		p.step("HOTKEY> ", "\033[5~");
		p.step("ESC> ", "\033");
		p.step("COMPLETE> ", "al\t");
		p.wait("\033[6n");
		p.send("h\033[7;3R\t\n");
		p.step("FILE> ", "fold\t\n");
		p.step("REGULAR> ", "reg\t\n");
		p.step("SEMICOLON> ", "first;reg\t\n");
		p.step("HIDDEN> ", ".hid\t\n");
		p.step("PARENT> ", "..\t\n");
		p.step("NESTED-PARENT> ", "folder name/..\t\n");
		p.step("HOME-PARENT> ", "~/..\t\n");
		p.step("SYMLINK> ", "link\t\n");
		p.step("AMBIGUOUS> ", "sha\t\n");
		p.step("MISSING> ", "missing/path\t\n");
		p.step("HOME> ", "~/fold\t\n");
		p.step("CUSTOM> ", "ok\n");
		p.step("EOF> ", "\004");
		p.wait("NATIVE-EDITOR-PASS");
		int status = 0;
		check(posix::waitpid(p.pid, &status, 0) == p.pid, "waitpid");
		p.pid = -1;
		check(posix::exited(status) && posix::exitStatus(status) == 0, "child result");
		std::cout << "PASS: native editor PTY regression (" << (std::getenv("LC_ALL") ? std::getenv("LC_ALL") : "default locale") << ")\n";
		return 0;
	} catch (const std::exception& e) { std::cerr << isocmd_tests::terminal_diagnostics::preview(e.what());
		isocmd_tests::terminal_diagnostics::printOutput(p.output);
		return 1;
	}
}
