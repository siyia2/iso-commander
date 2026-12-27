// SPDX-License-Identifier: GPL-3.0-or-later

module;

/**
 * @file lineEditor.cpp
 * @brief Native POSIX line editing, key dispatch, history and completion.
 *
 * All editor state belongs to the UI thread. Ordinary prompts use a
 * SIGWINCH self-pipe with a low-frequency safety check; specialized guards
 * can override it.
 * Buffer positions are byte offsets, with UTF-8 code-point navigation.
 */

#ifdef ISOCMD_TEST_TERMINAL_SYNC
#include "../../../../tests/common/terminalSync.h"
#endif
module isocmd.frontend.util.editor.lineEditor;

import std;
import isocmd.frontend.util.terminal.resizeChannel;
import isocmd.backend.platform.posix;

const char* editorLineBuffer = nullptr;
const char* editorPrompt = nullptr;
int editorCursor = 0, editorBufferEnd = 0, editorDone = 0;
int editorCatchSigwinch = 1;
int editorCompletionAppendCharacter = ' ', editorCompletionHandled = 0;
EditorHook *editorEventHook = nullptr, *editorStartupHook = nullptr;
EditorRedisplay* editorResizeHook = nullptr;
int editorResizeWakeFd = -1;
bool editorResizeSafetyCheck = false;
EditorRedisplay* editorRedisplayHook = editorRedisplay;
EditorCompletion* editorCompletionHook = nullptr;
EditorCompletionDisplay* editorCompletionDisplayHook = nullptr;
EditorInputReader* editorInputReader = editorReadByte;
EditorCommand* editorLastCommand = nullptr;

namespace native_editor {
	using namespace std::chrono;
	using std::string, std::string_view;
	constexpr auto eventInterval = milliseconds(100);
	constexpr auto watcherResizeFallbackInterval = milliseconds(16);
	constexpr auto resizeSafetyInterval = milliseconds(100);
	std::vector<string> history;
	string promptStorage;
	constexpr int escapeTimeout = 10;

	/**
	 * @brief State owned by one active input session.
	 */
	struct Session {
		string text, draft;
		std::size_t textRevision = 0;
		posix::winsize size{};
		std::size_t historyPos = history.size();
		/**
		 * Only entries edited and left during navigation need a session-local copy.
		 */
		std::map<std::size_t, string> historyEdits;
		bool eof = false, firstDraw = true;
		int draftPoint = 0;
		steady_clock::time_point nextHook = steady_clock::now();
		steady_clock::time_point nextResize = nextHook;
	};
	Session* current = nullptr;
	/**
	 * UI-thread-only typeahead, retained across prompt boundaries.
	 */
	std::deque<unsigned char> queued;

	/**
	 * @brief Synchronizes the exposed buffer pointer and byte offsets with the active session.
	 *
	 * Clamps the cursor to the current buffer length. Does nothing without an
	 * active session.
	 */
	void syncBuffer() {
		if (!current) {
			return;
		}
		editorLineBuffer = current->text.c_str();
		editorBufferEnd = static_cast<int>(current->text.size());
		editorCursor = std::clamp(editorCursor, 0, editorBufferEnd);
	}

	/**
	 * @brief Replaces a byte range in the active buffer.
	 *
	 * Clamps the range, rejects results exceeding @c INT_MAX bytes, moves the cursor after the
	 * replacement.
	 *
	 * @param start Inclusive starting byte offset.
	 * @param end Exclusive ending byte offset.
	 * @param value Replacement text; may alias the active buffer.
	 */
	void replace(int start, int end, string_view value) {
		if (!current) {
			return;
		}
		start = std::clamp(start, 0, editorBufferEnd);
		end = std::clamp(end, start, editorBufferEnd);
		if (value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max() - (editorBufferEnd - (end - start)))) {
			return;
		}
		// Copy first: callers may pass a substring of the active buffer.
		string copy(value);
		if (current->text.compare(start, end - start, copy) != 0) {
			++current->textRevision;
		}
		current->text.replace(start, end - start, copy);
		editorCursor = start + static_cast<int>(copy.size());
		syncBuffer();
	}

	/**
	 * @brief Retains edits to the recalled entry before navigating away.
	 *
	 * Empty edits are kept: the persistent history writer omits empty lines.
	 * Unchanged entries need no copy, and reverting an edit removes it.
	 */
	void rememberHistoryEdit(Session& s) {
		if (s.historyPos >= history.size()) {
			return;
		}
		if (s.text == history[s.historyPos]) {
			s.historyEdits.erase(s.historyPos);
		} else {
			s.historyEdits.insert_or_assign(s.historyPos, s.text);
		}
	}

	/**
	 * @brief Recalls a pending edit instead of its original history entry, when present.
	 */
	void recallHistory(Session& s) {
		const auto edit = s.historyEdits.find(s.historyPos);
		replace(0, editorBufferEnd, edit == s.historyEdits.end() ? history[s.historyPos] : edit->second);
	}

	/**
	 * @brief Finds the preceding UTF-8 code-point boundary.
	 *
	 * @param p Current byte offset.
	 * @return Previous byte offset, or zero at the start.
	 */
	int previous(int p) {
		if (!current || p <= 0) {
			return 0;
		}
		--p;
		while (p > 0 && (static_cast<unsigned char>(current->text[p]) & 0xc0) == 0x80) {
			--p;
		}
		return p;
	}

	/**
	 * @brief Finds the following UTF-8 code-point boundary.
	 *
	 * @param p Current byte offset.
	 * @return Next byte offset, or the buffer end.
	 */
	int next(int p) {
		if (!current || p >= editorBufferEnd) {
			return editorBufferEnd;
		}
		++p;
		while (p < editorBufferEnd && (static_cast<unsigned char>(current->text[p]) & 0xc0) == 0x80) {
			++p;
		}
		return p;
	}

	/**
	 * @brief Inserts text at the cursor.
	 *
	 * @param value Text to insert.
	 */
	void insert(string_view value) {
		if (!current || value.empty()) {
			return;
		}
		replace(editorCursor, editorCursor, value);
	}

	/** @brief Absolute boundaries used by both navigation and deletion. */
	int lineStart(int) { return 0; }

	/** @brief Position just beyond the final byte. */
	int lineEnd(int) { return editorBufferEnd; }

	/** @brief Navigate to a UTF-8 boundary or a line endpoint. */
	template<int (*boundary)(int)>
	int moveTo(int, int) {
		editorCursor = boundary(editorCursor);
		return 0;
	}

	/** @brief Erase between the cursor and the corresponding navigation target. */
	template<int (*boundary)(int)>
	int eraseTo(int, int) {
		const int target = boundary(editorCursor);
		const auto [begin, end] = std::minmax(editorCursor, target);
		if (begin != end) {
			replace(begin, end, {});
		}
		return 0;
	}

	/**
	 * @brief Moves to the midpoint, before the central code point on odd-length lines.
	 */
	int middle(int, int) {
		int first = 0, last = editorBufferEnd;
		while (first < last) {
			last = previous(last);
			if (first < last) {
				first = next(first);
			}
		}
		editorCursor = first;
		return 0;
	}

	/**
	 * @brief Signals EOF for an empty buffer; otherwise deletes forward.
	 */
	int eofOrDelete(int, int) {
		if (!editorBufferEnd) {
			current->eof = true;
			editorDone = 1;
		} else {
			eraseTo<next>(1, 0);
		}
		return 0;
	}

	/**
	 * @brief Consumes a key without modifying editor state.
	 */
	int noAction(int, int) { return 0; }

	/**
	 * @brief Clears the terminal screen and homes the cursor.
	 */
	int clear(int, int) {
		std::fputs("\033[H\033[2J", posix::outputStream());
		return 0;
	}

	/**
	 * @brief Normalizes supported alternate terminal key sequences.
	 *
	 * @param key Original key sequence.
	 * @return Canonical sequence, or the original view if no alias matches.
	 */
	string_view canonical(string_view key) {
		if (key == "\033OA") {
			return "\033[A";
		}
		if (key == "\033OB") {
			return "\033[B";
		}
		if (key == "\033OC") {
			return "\033[C";
		}
		if (key == "\033OD") {
			return "\033[D";
		}
		if (key == "\033OH" || key == "\033[1~" || key == "\033[7~") {
			return "\033[H";
		}
		if (key == "\033OF" || key == "\033[4~" || key == "\033[8~") {
			return "\033[F";
		}
		return key;
	}

	constinit std::array<std::pair<string_view, EditorCommand*>, 9> sequenceKeys = {{
		{"\033[H", moveTo<lineStart>}, {"\033[F", moveTo<lineEnd>},
		{"\033[D", moveTo<previous>}, {"\033[C", moveTo<next>}, {"\033[3~", eraseTo<next>},
		{"\033[A", editorPreviousHistory}, {"\033[B", editorNextHistory},
		{"\033[5~", editorPreviousHistory}, {"\033[6~", editorNextHistory}
	}};

	constinit auto byteKeys = [] {
		std::array<EditorCommand*, 256> k{};
		for (int i = 32; i <= 255; ++i) {
			if (i != 127) {
				k[i] = editorInsertKey;
			}
		}
		k['\r'] = k['\n'] = editorSubmit;
		k['\t'] = editorComplete;
		k['\f'] = clear;
		k['\010'] = k['\177'] = eraseTo<previous>;
		k['\004'] = eofOrDelete;
		k['\007'] = middle;
		k['\025'] = eraseTo<lineStart>;
		k['\013'] = eraseTo<lineEnd>;
		k['\033'] = noAction;
		return k;
	}();

	/**
	 * @brief Locate a supported binding, including slots whose handler is disabled.
	 */
	EditorCommand** binding(string_view key) {
		if (key.size() == 1) {
			return &byteKeys[static_cast<unsigned char>(key.front())];
		}
		const auto name = canonical(key);
		for (auto& [sequence, handler] : sequenceKeys) {
			if (sequence == name) {
				return &handler;
			}
		}
		return nullptr;
	}

	/**
	 * @brief Flush a terminal control sequence before reading further input.
	 */
	void sendControl(const char* sequence) {
		auto* out = posix::outputStream();
		std::fputs(sequence, out);
		std::fflush(out);
	}

	/**
	 * @brief Apply terminal attributes, retrying interrupted calls.
	 */
	bool applyMode(const posix::termios& mode) {
		while (posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSANOW, &mode) < 0) {
			if (posix::error() != posix::kEINTR) {
				return false;
			}
		}
		return true;
	}

	/**
	 * @brief RAII guard for terminal input mode and bracketed paste.
	 */
	struct TerminalGuard {
		posix::termios saved{};
		bool raw = false, bracketed = false;

		/**
		 * @brief Saves terminal attributes and enters noncanonical, no-echo input mode.
		 *
		 * Preserves signal generation and enables bracketed paste when stdout is a terminal.
		 */
		TerminalGuard() {
			if (posix::tcgetattr(posix::kSTDIN_FILENO, &saved) != 0) {
				return;
			}
			auto mode = saved;
			mode.c_lflag &= ~(posix::kICANON | posix::kECHO | posix::kECHONL | posix::kIEXTEN);
			mode.c_iflag &= ~(posix::kIXON | posix::kIXOFF | posix::kISTRIP | posix::kINLCR | posix::kIGNCR | posix::kICRNL);
			mode.c_cc[posix::kVMIN] = 1;
			mode.c_cc[posix::kVTIME] = 0;
			raw = applyMode(mode);
			bracketed = raw && posix::isatty(posix::fileno(posix::outputStream()));
			if (bracketed) {
				sendControl("\033[?2004h");
			}
		}

		/**
		 * @brief Disables bracketed paste and restores saved terminal attributes.
		 *
		 * Retries interrupted terminal restoration calls.
		 */
		~TerminalGuard() {
			if (bracketed) {
				sendControl("\033[?2004l");
			}
			if (raw) {
				applyMode(saved);
			}
		}
	};

	/**
	 * @brief Invokes the configured redisplay hook, if present.
	 */
	void redraw() {
		if (editorRedisplayHook) {
			editorRedisplayHook();
		}
	}

	/**
	 * @brief Checks the terminal size when no dedicated resize watcher owns repainting.
	 */
	void checkTerminalSize() {
		if (!editorCatchSigwinch || (editorInputReader && editorInputReader != editorReadByte)) {
			return;
		}
		posix::winsize size{};
		if (posix::ioctl(posix::kSTDOUT_FILENO, posix::kTIOCGWINSZ, &size) == 0 && size.ws_row && size.ws_col &&
			(current->size.ws_row != size.ws_row || current->size.ws_col != size.ws_col)) {
			current->size = size;
			redraw();
		}
	}

	using EditorWake = ResizeChannel<ResizeOwner::Editor>;

	/**
	 * @brief Installs default resize handling only when no specialized watcher
	 *        or input reader owns the prompt. Restores the previous state on exit.
	 *
	 * A blocked SIGWINCH, non-default signal disposition or failed pipe or
	 * signal installation leaves the 100 ms timed resize-hook fallback enabled.
	 * All repainting runs on the editor thread.
	 */
	struct OrdinaryResizeGuard {
		EditorRedisplay* savedHook = editorResizeHook;
		int savedWakeFd = editorResizeWakeFd;
		posix::SignalAction previousWinch{};
		bool active = false, installed = false;

		/**
		 * @brief Install a resize wakeup when the default editor owns the terminal.
		 */
		OrdinaryResizeGuard() {
			if (!editorCatchSigwinch || editorResizeHook ||
				(editorInputReader && editorInputReader != editorReadByte) ||
				!posix::isatty(posix::kSTDOUT_FILENO)) {
				return;
			}

			active = true;
			editorResizeHook = checkTerminalSize;
			editorResizeWakeFd = -1;

			// A blocked SIGWINCH cannot reliably wake the editor. Keep the
			// timed fallback without changing the caller's signal mask.
			posix::sigset_t mask{};
			if (posix::sigprocmask(posix::kSIG_SETMASK, nullptr, &mask) != 0 ||
				posix::sigismember(&mask, posix::kSIGWINCH) != 0) {
				return;
			}

			// Do not wrap a caller-owned handler: only the kernel can preserve
			// its signal mask, flags and one-shot reset semantics.
			if (posix::sigaction(posix::kSIGWINCH, nullptr, &previousWinch) != 0 ||
				posix::signalHandler(previousWinch) != posix::defaultSignal()) {
				return;
			}

			installed = EditorWake::start();
			if (installed) {
				editorResizeWakeFd = EditorWake::fd();
			}
		}

		/**
		 * @brief Restore the prior resize callback, descriptor and signal disposition.
		 */
		~OrdinaryResizeGuard() {
			if (!active) {
				return;
			}
			if (installed) {
				EditorWake::stop();
			}
			editorResizeHook = savedHook;
			editorResizeWakeFd = savedWakeFd;
		}

		/**
		 * @brief Disallow copy construction of this OrdinaryResizeGuard instance.
		 */
		OrdinaryResizeGuard(const OrdinaryResizeGuard&) = delete;

		/**
		 * @brief Disallow copy assignment of this OrdinaryResizeGuard instance.
		 */
		OrdinaryResizeGuard& operator=(const OrdinaryResizeGuard&) = delete;
	};

	/**
	 * @brief Ordinary prompts and opted-in watchers also check for missed resize signals.
	 */
	bool timedResize() {
		return editorResizeHook && (editorResizeWakeFd < 0 || editorResizeHook == checkTerminalSize || editorResizeSafetyCheck);
	}

	/**
	 * @brief Services resize and background events on independent deadlines.
	 *
	 * Ordinary prompts use a safety check even with a wake pipe: a detached
	 * PTY or a resize while another job owns the terminal may send no signal.
	 * Ordinary prompts check every 100 ms with or without a wake pipe.
	 * Specialized hooks without a wake pipe check every 16 ms; those with
	 * a wake pipe remain strictly event-driven unless opted in.
	 */
	void idle() {
		const auto now = steady_clock::now();
		if (timedResize() && now >= current->nextResize) {
			const bool watcherFallback = editorResizeWakeFd < 0 && editorResizeHook != checkTerminalSize;
			current->nextResize = now + (watcherFallback ? watcherResizeFallbackInterval : resizeSafetyInterval);
			editorResizeHook();
		}
		if (!editorDone && editorEventHook && now >= current->nextHook) {
			current->nextHook = now + eventInterval;
			editorEventHook();
		}
	}

	constexpr int timeout = -2;

	/**
	 * @brief Computes the remaining wait until an absolute deadline.
	 *
	 * @param deadline Absolute deadline for the next event or byte.
	 * @return Remaining milliseconds, rounded up to avoid premature wakeups.
	 */
	int remainingWait(steady_clock::time_point deadline) {
		return static_cast<int>(std::max(milliseconds::zero(),
			ceil<milliseconds>(deadline - steady_clock::now())).count());
	}

	/**
	 * @brief Computes the polling interval for a timed or idle-aware read.
	 *
	 * @param wait Requested timeout in milliseconds, negative for an indefinite read.
	 * @param deadline Absolute deadline for a timed read.
	 * @return Remaining milliseconds, or -1 for an unrestricted poll.
	 */
	int pollInterval(int wait, steady_clock::time_point deadline) {
		if (wait >= 0) {
			return static_cast<int>(std::max(0LL, static_cast<long long>(
				duration_cast<milliseconds>(deadline - steady_clock::now()).count())));
		}
		const bool periodic = editorEventHook != nullptr;
		if (!timedResize()) {
			return periodic ? remainingWait(current->nextHook) : -1;
		}
		return remainingWait(periodic ? std::min(current->nextResize, current->nextHook) : current->nextResize);
	}

	/**
	 * @brief Returns the configured input reader, falling back to the native byte reader.
	 */
	EditorInputReader* inputReader() {
		return editorInputReader ? editorInputReader : editorReadByte;
	}

	/**
	 * @brief Retry interrupted reads from the terminal or resize pipe.
	 */
	posix::ssize_t readInput(int fd, void* buffer, std::size_t size) {
		posix::ssize_t n;
		do {
			n = posix::read(fd, buffer, size);
		} while (n < 0 && posix::error() == posix::kEINTR);
		return n;
	}

	/**
	 * @brief Consumes a batch of resize notifications and invokes the resize hook.
	 *
	 * @param fd Borrowed nonblocking descriptor reported readable by poll().
	 */
	void serviceResize(int fd) {
		char notifications[256];
		const auto n = readInput(fd, notifications, sizeof notifications);
		if (n > 0 && editorResizeHook) {
			if (editorResizeHook == checkTerminalSize || editorResizeSafetyCheck) {
				current->nextResize = steady_clock::now() + resizeSafetyInterval;
			}
			editorResizeHook();
		} else if (n == 0 || (n < 0 && posix::error() != posix::kEAGAIN && posix::error() != posix::kEWOULDBLOCK)) {
			editorResizeWakeFd = -1;
		}
	}

	/**
	 * @brief Waits for keyboard input or a resize notification.
	 *
	 * Timed reads finish decoding a key before repainting. When both sources
	 * are ready, handle the resize first, then return keyboard readiness.
	 * @param wait Requested byte timeout, negative for an ordinary wait.
	 * @param deadline Absolute deadline for timed reads.
	 * @return Positive for stdin readiness, zero for other events, or -1 on error.
	 */
	int pollInput(int wait, steady_clock::time_point deadline) {
		posix::pollfd fds[] = {
			{posix::kSTDIN_FILENO, posix::kPOLLIN, 0},
			{wait < 0 && editorResizeHook ? editorResizeWakeFd : -1, posix::kPOLLIN, 0}
		};
		const int ready = posix::poll(fds, 2, pollInterval(wait, deadline));
		if (ready <= 0) {
			return ready;
		}
		if (fds[1].revents & (posix::kPOLLERR | posix::kPOLLHUP | posix::kPOLLNVAL)) {
			editorResizeWakeFd = -1;
		}
		if (fds[1].revents & posix::kPOLLIN) {
			serviceResize(fds[1].fd);
			// A repaint can collect typeahead through a cursor-position query.
			// Recheck stdin rather than trusting readiness from before the hook.
			if (!queued.empty() || editorDone) {
				return 0;
			}
			fds[0].revents = 0;
			return posix::poll(fds, 1, 0);
		}
		return fds[0].revents != 0 ? 1 : 0;
	}

	/**
	 * @brief Reads a byte from typeahead or the configured input reader.
	 *
	 * @param wait Maximum wait in milliseconds; negative for an indefinite wait with idle processing.
	 * @return Unsigned byte value, @c EOF on input failure or termination, or @c timeout when the deadline expires.
	 */
	int inputByte(int wait = -1) {
		const auto deadline = steady_clock::now() + milliseconds(std::max(wait, 0));
		for (;;) {
			if (wait < 0) {
				idle();
			}
			if (editorDone) {
				return posix::kEOF;
			}
			const int pending = editorTakePendingInput();
			if (pending >= 0) {
				return pending;
			}
			if (wait < 0 && inputReader() != editorReadByte) {
				return inputReader()(posix::inputStream());
			}
			const int ready = pollInput(wait, deadline);
			if (editorDone) {
				return posix::kEOF;
			}
			if (ready > 0) {
				return inputReader()(posix::inputStream());
			}
			if (ready == 0 && wait >= 0) {
				return timeout;
			}
			if (ready < 0 && posix::error() != posix::kEINTR) {
				return posix::kEOF;
			}
			if (wait >= 0 && steady_clock::now() >= deadline) {
				return timeout;
			}
		}
	}

	/**
	 * @brief Collects an escape-prefixed terminal key sequence.
	 *
	 * Recognizes CSI and SS3 sequences and retains a second Escape as typeahead.
	 * @return Collected bytes, including the initial Escape.
	 */
	string readEscapeKey() {
		string key(1, '\033');
		int c = inputByte(escapeTimeout);
		if (c < 0) {
			return key;
		}
		if (c == 27) {
			queued.push_front(27);
			return key;
		}
		key += static_cast<char>(c);
		if (c != '[' && c != 'O') {
			return key;
		}
		// CSI/SS3: parameter and intermediate bytes followed by a final byte.
		for (int i = 0; i < 64; ++i) {
			c = inputByte(escapeTimeout);
			if (c < 0) {
				break;
			}
			if (c < 0x20 || c > 0x7e) {
				// A malformed CSI must not consume Enter, another Escape or UTF-8 input.
				queued.push_front(c);
				break;
			}
			key += static_cast<char>(c);
			if (c >= 0x40) {
				break;
			}
		}
		return key;
	}

	/**
	 * @brief Appends the continuation bytes of a UTF-8 sequence.
	 *
	 * @param key Initial byte, followed by any collected continuation bytes.
	 * @param first UTF-8 leading byte determining the expected sequence length.
	 */
	void readUtf8Tail(string& key, int first) {
		const int length = first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
		for (int i = 1; i < length; ++i) {
			const int c = inputByte(escapeTimeout);
			if (c < 0) {
				break;
			}
			if ((c & 0xc0) != 0x80) {
				queued.push_front(static_cast<unsigned char>(c));
				break;
			}
			key += static_cast<char>(c);
		}
	}

	/**
	 * @brief Collects a terminal key sequence or UTF-8 byte sequence.
	 *
	 * @param first First byte already read from input.
	 * @return Collected bytes; may be incomplete on timeout.
	 */
	string readKey(int first) {
		if (first == 27) {
			return readEscapeKey();
		}
		string key(1, static_cast<char>(first));
		if (first >= 0xc2 && first <= 0xf4) {
			readUtf8Tail(key, first);
		}
		return key;
	}

	/**
	 * @brief Reads and inserts a bracketed-paste payload.
	 *
	 * Consumes the closing paste marker, normalizes CR and CRLF to LF, and inserts the payload
	 * without submitting the prompt.
	 */
	void bracketedPaste() {
		constexpr string_view terminator = "\033[201~";
		string payload, pending;
		bool afterCR = false;
		while (!editorDone) {
			const int c = inputByte();
			if (c < 0) {
				if (!editorDone) {
					current->eof = true;
					editorDone = 1;
				}
				return;
			}
			pending += static_cast<char>(c);
			while (!terminator.starts_with(pending)) {
				const char ch = pending.front();
				if (ch) {
					if (!afterCR || ch != '\n') {
						payload += ch == '\r' ? '\n' : ch;
					}
					afterCR = ch == '\r';
				}
				pending.erase(0, 1);
			}
			if (pending == terminator) {
				break;
			}
		}
		// Pasted line endings stay in the buffer, never submit commands.
		insert(payload);
		editorLastCommand = nullptr;
	}

	/**
	 * @brief Identifies commands that only reposition the input cursor.
	 */
	bool cursorCommand(EditorCommand* fn) {
		return fn == moveTo<previous> || fn == moveTo<next> || fn == middle ||
			fn == moveTo<lineStart> || fn == moveTo<lineEnd>;
	}

	/**
	 * Only these built-ins are known not to print, invoke application callbacks
	 * or modify any display state other than the text and cursor. Completion,
	 * clear-screen and custom keybindings must retain their normal redraw.
	 */
	/**
	 * @brief Identify editor commands whose effects can be checked against the saved display state.
	 */
	bool stateOnlyCommand(EditorCommand* fn) {
		return !fn || fn == noAction || fn == editorInsertKey ||
			cursorCommand(fn) ||
			fn == eraseTo<previous> || fn == eraseTo<next> || fn == eofOrDelete ||
			fn == eraseTo<lineStart> || fn == eraseTo<lineEnd> ||
			fn == editorPreviousHistory || fn == editorNextHistory;
	}

	/**
	 * @brief Dispatches a decoded key to its bound command or text insertion.
	 *
	 * Uses indexed lookup for single bytes, direct insertion for multibyte text, and canonical
	 * lookup for escape sequences.
	 *
	 * @param key Collected key or UTF-8 byte sequence.
	 * @return True if the command may need a redraw even with unchanged text/cursor.
	 */
	bool dispatch(const string& key) {
		if (key == "\033[200~") {
			bracketedPaste();
			return false;
		}
		const auto byte = static_cast<unsigned char>(key.front());
		const bool single = key.size() == 1;
		if (!single && byte >= 0x80) {
			insert(key);
			editorLastCommand = editorInsertKey;
			return false;
		}

		const auto sequence = single ? string_view(key) : canonical(key);
		const auto fn = single ? byteKeys[byte] : editorKeySequenceHandler(sequence);
		if (single && fn == editorInsertKey) {
			if (byte) {
				insert(key);
			}
		} else if (fn) {
			fn(1, static_cast<unsigned char>(sequence.back()));
		}
		editorLastCommand = fn;
		return !stateOnlyCommand(fn);
	}

	/**
	 * @brief Processes input until submission, cancellation or end of input.
	 */
	static void processSessionInput(Session& session) {
		while (!editorDone) {
			const int byte = inputByte();
			if (byte < 0) {
				if (!editorDone) {
					session.eof = session.text.empty();
					editorDone = 1;
				}
				break;
			}
			const auto key = readKey(byte);
			const auto revision = session.textRevision;
			const int cursor = editorCursor;
			const bool force = dispatch(key);
			if (!editorDone && (force || revision != session.textRevision || cursor != editorCursor)) {
				redraw();
			}
		}
	}

	/**
	 * @brief Finds the common prefix of a nonempty candidate vector.
	 *
	 * The input vector must contain at least one candidate.
	 *
	 * @param values Nonempty vector of candidate strings.
	 * @return Common prefix without a trailing partial UTF-8 code point.
	 */
	string commonPrefix(const std::vector<string>& values) {
		string prefix = values.front();
		for (const auto& value : values) {
			std::size_t i = 0;
			while (i < prefix.size() && i < value.size() && prefix[i] == value[i]) {
				++i;
			}
			// Never insert a partial UTF-8 character.
			while (i && i < prefix.size() && (static_cast<unsigned char>(prefix[i]) & 0xc0) == 0x80) {
				--i;
			}
			prefix.resize(i);
		}
		return prefix;
	}

	/**
	 * @brief Expands a leading ~/ using HOME for filesystem lookup.
	 *
	 * @param path Path to expand, left unchanged when HOME is unavailable.
	 */
	void expandHome(string& path) {
		if (!path.starts_with("~/")) {
			return;
		}
		if (const char* home = std::getenv("HOME")) {
			path.replace(0, 1, home);
		}
	}

	/**
	 * @brief Checks whether a directory entry is eligible for completion.
	 *
	 * @param name Directory entry name.
	 * @param partial Typed filename prefix.
	 * @return True for matching names, including hidden files and the parent directory only when requested.
	 */
	bool matchesFilename(string_view name, string_view partial) {
		if (name == "..") {
			return partial == "..";
		}
		return name != "." && name.starts_with(partial) &&
			(!name.starts_with('.') || partial.starts_with('.'));
	}

	/**
	 * @brief Appends a slash to a sole directory match, including directory symlinks.
	 *
	 * @param values Filesystem completion candidates.
	 */
	void markDirectoryMatch(std::vector<string>& values) {
		if (values.size() != 1) {
			return;
		}
		string actual = values.front();
		expandHome(actual);
		posix::Stat info{};
		if (posix::stat(actual.c_str(), &info) == 0 && posix::isDirectory(info.st_mode)) {
			values.front() += '/';
			editorCompletionAppendCharacter = 0;
		}
	}

	/**
	 * @brief Collects matching filesystem names using standard filesystem traversal.
	 *
	 * Expands ~/ for lookup, preserves the typed path prefix and filters hidden entries unless
	 * explicitly requested. A sole directory match receives a trailing slash and suppresses the
	 * append character.
	 *
	 * @param text Partial path to complete.
	 * @return Sorted, deduplicated completion vector, with a common prefix when multiple matches exist.
	 */
	std::vector<string> fileMatches(const string& text) {
		const auto slash = text.rfind('/');
		const auto base = slash == string::npos ? string{} : text.substr(0, slash + 1);
		const auto partial = text.substr(base.size());
		string directory = base.empty() ? "." : base;
		expandHome(directory);
		std::vector<string> values;
		std::error_code ec;
		std::filesystem::directory_iterator it(directory, ec), end;
		if (ec) {
			return values;
		}
		// directory_iterator omits dot entries; retain explicit parent completion.
		if (partial == "..") {
			values.emplace_back(base + "..");
		}
		for (; it != end; it.increment(ec)) {
			if (ec) {
				break;
			}
			const auto name = it->path().filename().native();
			if (!matchesFilename(name, partial)) {
				continue;
			}
			values.emplace_back(base);
			values.back().append(name);
		}
		markDirectoryMatch(values);
		return editorCompletionMatches(std::move(values));
	}

	/**
	 * @brief Prints a prompt without its nonprinting marker bytes.
	 *
	 * @param out Destination stream.
	 * @param prompt Prompt text or final prompt line.
	 */
	void printPrompt(std::FILE* out, string_view prompt) {
		for (char c : prompt) {
			if (c != '\001' && c != '\002') {
				std::fputc(c, out);
			}
		}
	}

	/**
	 * @brief Renders the fallback input buffer and restores the cursor position.
	 *
	 * @param out Destination terminal stream.
	 */
	void printInputBuffer(std::FILE* out) {
		for (unsigned char c : current->text) {
			if (c < 32 || c == 127) {
				std::fputc('^', out);
				std::fputc(c ^ 64, out);
			} else {
				std::fputc(c, out);
			}
		}
		std::fputs("\033[K", out);
		// Fallback only; production interactive prompts use FixedPrompt.
		if (editorCursor < editorBufferEnd) {
			std::fprintf(out, "\033[%dD", editorBufferEnd - editorCursor);
		}
	}

	/**
	 * @brief Inserts a unique completion and its configured append character.
	 *
	 * @param replacement Unique matching candidate.
	 * @param text Original token text.
	 * @param start Token start byte offset.
	 * @param finish Token end byte offset.
	 */
	void insertUniqueMatch(string replacement, string_view text, int start, int finish) {
		if (editorCompletionAppendCharacter &&
			(finish == editorBufferEnd || current->text[finish] != editorCompletionAppendCharacter)) {
			replacement += static_cast<char>(editorCompletionAppendCharacter);
		}
		if (replacement != text) {
			replace(start, finish, replacement);
		}
	}

	/**
	 * @brief Applies the common prefix and optionally displays multiple matches.
	 *
	 * @param matches Common prefix followed by individual candidates.
	 * @param text Original token text.
	 * @param start Token start byte offset.
	 * @param finish Token end byte offset.
	 * @param mode Completion mode, as accepted by editorCompleteInternal().
	 */
	void completeMultiple(const std::vector<string>& matches, string_view text,
		int start, int finish, int mode) {
		const int count = static_cast<int>(matches.size()) - 1;
		int maxLength = 0;
		for (std::size_t i = 1; i < matches.size(); ++i) {
			maxLength = std::max(maxLength, static_cast<int>(matches[i].size()));
		}
		if (mode != '?' && matches.front().size() > text.size()) {
			replace(start, finish, matches.front());
		}
		if ((mode == '?' || mode == '!') && editorCompletionDisplayHook) {
			editorCompletionDisplayHook(matches, count, maxLength);
		}
	}

	/**
	 * @brief Parses a decimal cursor coordinate without integer overflow.
	 *
	 * @param value Coordinate bytes.
	 * @return Positive coordinate, or zero for invalid, zero or overflowing values.
	 */
	int parseCoordinate(string_view value) {
		int n = 0;
		const auto end = value.data() + value.size();
		const auto [ptr, ec] = std::from_chars(value.data(), end, n);
		return ec == std::errc{} && ptr == end && n > 0 ? n : 0;
	}

	/**
	 * @brief Extracts a trailing cursor-position report, preserving preceding input.
	 *
	 * @param bytes Collected terminal input, ending in R. The valid report is removed.
	 * @return Reported row, or zero if the suffix is not a valid report.
	 */
	int extractCursorRow(string& bytes) {
		const auto start = bytes.rfind("\033[");
		if (start == string::npos) {
			return 0;
		}
		const auto response = string_view(bytes).substr(start + 2, bytes.size() - start - 3);
		const auto semicolon = response.find(';');
		if (semicolon == string_view::npos) {
			return 0;
		}
		const int row = parseCoordinate(response.substr(0, semicolon));
		if (!row || !parseCoordinate(response.substr(semicolon + 1))) {
			return 0;
		}
		bytes.resize(start);
		return row;
	}
} // namespace native_editor

using namespace native_editor;

/**
 * @brief Clears stored history and resets the active session's history navigation state.
 */
void editorClearHistory() {
	history.clear();
	if (current) {
		current->historyPos = 0;
		current->historyEdits.clear();
		current->draft.clear();
		current->draftPoint = 0;
	}
}

/**
 * @brief Appends a nonempty entry to the in-memory history.
 *
 * @param s Entry to store.
 */
void editorAddHistory(string_view s) {
	if (!s.empty()) {
		history.emplace_back(s);
	}
}

/**
 * @brief Exposes the in-memory history for reading.
 *
 * @return Const reference to the stored entries in insertion order.
 */
const std::vector<string>& editorHistoryList() { return history; }

/**
 * @brief Initializes character classification and decoding for UTF-8 input.
 *
 * Honors the environment locale and attempts UTF-8 fallbacks when necessary. Call at startup
 * before creating worker threads, since setlocale changes process-wide state.
 */
void editorInitializeLocale() {
	// The UI emits UTF-8 even when started under the C/POSIX locale.
	// Set only LC_CTYPE, once at process startup, before starting workers.
	std::setlocale(posix::kLC_CTYPE, "");
	const string_view codeset(posix::nl_langinfo(posix::kCODESET));
	if (codeset != "UTF-8" && codeset != "UTF8") {
		if (!std::setlocale(posix::kLC_CTYPE, "C.UTF-8")) {
			std::setlocale(posix::kLC_CTYPE, "en_US.UTF-8");
		}
	}
}

/**
 * @brief Sets or clears a single-byte keybinding.
 *
 * @param key Byte value in the range 0–255.
 * @param fn Command handler, or nullptr to unbind.
 * @return Zero on success, or -1 for an invalid byte value.
 */
int editorBindKey(int key, EditorCommand* fn) {
	if (key < 0 || key > 255) {
		return - 1;
	}
	byteKeys[key] = fn;
	return 0;
}

/**
 * @brief Sets or clears a key-sequence binding.
 *
 * Single-byte keys use the fixed array; recognized aliases share a canonical binding.
 * Only supported terminal sequences can be rebound.
 *
 * @param key Nonempty byte or escape sequence.
 * @param fn Command handler, or nullptr to disable the binding.
 * @return Zero on success, or -1 for an empty or unsupported sequence.
 */
int editorBindKeySequence(string_view key, EditorCommand* fn) {
	auto slot = binding(key);
	if (!slot) {
		return -1;
	}
	*slot = fn;
	return 0;
}

/**
 * @brief Looks up the handler for a byte or terminal key sequence.
 *
 * @param key Key sequence to look up.
 * @return Bound command, or nullptr if no active binding exists.
 */
EditorCommand* editorKeySequenceHandler(string_view key) {
	auto slot = binding(key);
	return slot ? *slot : nullptr;
}

/**
 * @brief Reads one byte from the supplied stream descriptor, retrying on EINTR.
 *
 * @param stream Input stream whose file descriptor is read.
 * @return Unsigned byte value, or @c EOF on end of input or read failure.
 */
int editorReadByte(std::FILE* stream) {
	unsigned char c;
	return readInput(posix::fileno(stream), &c, 1) == 1 ? c : posix::kEOF;
}

/**
 * @brief Inserts repeated copies of a nonzero byte.
 *
 * @param count Number of copies; nonpositive values are ignored.
 * @param key Byte value in the range 1–255.
 * @return Zero, following the editor command convention.
 */
int editorInsertKey(int count, int key) {
	if (count > 0 && key > 0 && key <= 255) {
		insert(string(static_cast<std::size_t>(count), static_cast<char>(key)));
	}
	return 0;
}

/**
 * @brief Inserts text at the cursor.
 *
 * @param text Text to insert.
 */
void editorInsertText(string_view text) {
	insert(text);
}

/**
 * @brief Replaces the entire active input buffer.
 *
 * Preserves the previous cursor offset, clamped to the new buffer length.
 *
 * @param text New buffer contents.
 */
void editorReplaceLine(string_view text) {
	if (!current) {
		return;
	}
	int point = editorCursor;
	replace(0, editorBufferEnd, text);
	editorCursor = std::min(point, editorBufferEnd);
}

/**
 * @brief Copies a clamped byte range from the active input buffer.
 *
 * @param a Inclusive starting byte offset.
 * @param b Exclusive ending byte offset.
 * @return Owning copy of the range, or an empty string without an active session.
 */
string editorCopyText(int a, int b) {
	if (!current) {
		return {};
	}
	a = std::clamp(a, 0, editorBufferEnd);
	b = std::clamp(b, a, editorBufferEnd);
	return current->text.substr(a, b - a);
}

/**
 * @brief Marks the active input session as complete.
 */
int editorSubmit(int, int) {
	editorDone = 1;
	return 0;
}

/**
 * @brief Navigates backward through history, preserving edits and the current draft.
 *
 * @param count Number of entries to move backward; nonpositive values do not move.
 * @return Zero, following the editor command convention.
 */
int editorPreviousHistory(int count, int) {
	if (!current || count <= 0) {
		return 0;
	}
	auto& s = *current;
	if (s.historyPos >= history.size()) {
		s.historyPos = history.size();
		s.draft = s.text;
		s.draftPoint = editorCursor;
	}
	if (s.historyPos) {
		rememberHistoryEdit(s);
		s.historyPos -= std::min(s.historyPos, static_cast<std::size_t>(count));
		recallHistory(s);
	}
	return 0;
}

/**
 * @brief Navigates forward through history, retaining edits and restoring the draft at the end.
 *
 * @param count Number of entries to move forward; nonpositive values do not move.
 * @return Zero, following the editor command convention.
 */
int editorNextHistory(int count, int) {
	if (!current || count <= 0) {
		return 0;
	}
	auto& s = *current;
	if (s.historyPos < history.size()) {
		rememberHistoryEdit(s);
		s.historyPos = std::min(history.size(), s.historyPos + static_cast<std::size_t>(count));
		if (s.historyPos == history.size()) {
			replace(0, editorBufferEnd, s.draft);
			editorCursor = std::min(s.draftPoint, editorBufferEnd);
		} else {
			recallHistory(s);
		}
	}
	return 0;
}

/**
 * @brief Stores the prompt and updates the exposed prompt pointer.
 *
 * @param prompt Prompt text to copy into editor-owned storage.
 */
void editorSetPrompt(string_view prompt) {
	promptStorage = prompt;
	editorPrompt = promptStorage.c_str();
}
/**
 * Resize watchers synchronize the cached dimensions; the renderer queries the actual dimensions.
 */

/**
 * @brief Synchronizes the cached terminal dimensions with the resize watcher.
 *
 * @param rows Terminal height in rows.
 * @param cols Terminal width in columns.
 */
void editorSetScreenSize(int rows, int cols) {
	if (current) {
		current->size.ws_row = static_cast<unsigned short>(rows);
		current->size.ws_col = static_cast<unsigned short>(cols);
	}
}

/**
 * @brief Renders the prompt and buffer using the fallback redisplay implementation.
 *
 * Strips prompt marker bytes, renders control bytes visibly, and repositions the cursor using
 * byte offsets. Production interactive prompts use the custom FixedPrompt renderer.
 */
void editorRedisplay() {
	if (!current) {
		return;
	}
	std::FILE* out = posix::outputStream();
	const string_view p = editorPrompt ? editorPrompt : "";
	const auto split = p.rfind('\n');
	const bool tty = posix::isatty(posix::fileno(out));
	if (current->firstDraw) {
		printPrompt(out, p);
	} else if (tty) {
		std::fputc('\r', out);
		printPrompt(out, p.substr(split == string_view::npos ? 0 : split + 1));
	}
	current->firstDraw = false;
	if (tty) {
		printInputBuffer(out);
	}
	std::fflush(out);
}

/**
 * @brief Requests an immediate redraw through the configured redisplay hook.
 *
 * @return Zero.
 */
int editorForcedUpdateDisplay() {
	redraw();
	return 0;
}

/**
 * @brief Sorts and deduplicates completion candidates.
 *
 * @param values Candidate strings, taken by value.
 * @return Empty vector for no matches, a single candidate for a unique match, or the common prefix followed by all distinct candidates.
 */
std::vector<string> editorCompletionMatches(std::vector<string> values) {
	if (values.empty()) {
		return {};
	}
	std::sort(values.begin(), values.end());
	values.erase(std::ranges::unique(values).begin(), values.end());
	if (values.size() > 1) {
		values.insert(values.begin(), commonPrefix(values));
	}
	return values;
}

/**
 * @brief Completes the token preceding the cursor using the configured completion hook.
 *
 * Uses filesystem completion when the hook returns no candidates without marking completion
 * handled.
 *
 * @param mode Completion mode: ? for listing only, ! for insertion and listing, or another value for insertion only.
 * @return Zero, following the editor command convention.
 */
int editorCompleteInternal(int mode) {
	if (!current) {
		return 0;
	}
	const int finish = editorCursor;
	int start = finish;
	while (start > 0 && current->text[start - 1] != ';') {
		--start;
	}
	const auto text = current->text.substr(start, finish - start);
	editorCompletionHandled = 0;
	auto m = editorCompletionHook ? editorCompletionHook(text, start, finish) : std::vector<string>{};
	if (m.empty() && !editorCompletionHandled) {
		m = fileMatches(text);
	}
	if (m.empty()) {
		return 0;
	}
	if (m.size() == 1) {
		if (mode != '?') {
			insertUniqueMatch(std::move(m.front()), text, start, finish);
		}
	} else {
		completeMultiple(m, text, start, finish, mode);
	}
	return 0;
}

/**
 * @brief Completes the current token or displays matches on a repeated Tab press.
 */
int editorComplete(int, int) {
	editorCompletionAppendCharacter = ' ';
	return editorCompleteInternal(editorLastCommand == static_cast<EditorCommand*>(editorComplete) ? '?' : '\t');
}

/**
 * @brief Runs a synchronous native line-editing session.
 *
 * Installs a terminal guard, invokes startup and redisplay hooks, processes input until
 * completion, and restores terminal and exposed session state on scope exit. Nested sessions
 * are rejected with EBUSY.
 *
 * - @p prompt Prompt text displayed for the session.
 * - @p afterInitialDraw Optional callback invoked before waiting for input.
 * @return Submitted text (including an empty string), or @c std::nullopt on EOF without text or when another session is active.
 */
std::optional<string> editLine(string_view prompt, void (*afterInitialDraw)()) {
#ifdef ISOCMD_TEST_TERMINAL_SYNC
	isocmd_tests::terminal_sync::lineEditorStarted();
#endif
	if (current) {
		posix::error() = posix::kEBUSY;
		return std::nullopt;
	}
	Session session;

	// Clears exposed session state on normal exit or exception unwinding.
	struct Reset {
		// Restore the temporary state changed by this scope.
		~Reset() {
			current = nullptr;
			editorLineBuffer = nullptr;
			editorCursor = editorBufferEnd = editorDone = 0;
			editorLastCommand = nullptr;
			editorPrompt = nullptr;
		}
	} reset;
	current = &session;
	OrdinaryResizeGuard resizeGuard;
	// Query after installing the handler so a resize during setup is not lost.
	posix::ioctl(posix::kSTDOUT_FILENO, posix::kTIOCGWINSZ, &session.size);
	editorCursor = editorDone = 0;
	editorLastCommand = nullptr;
	syncBuffer();
	editorSetPrompt(prompt);
	TerminalGuard guard;
	if (editorStartupHook) {
		editorStartupHook();
	}
	redraw();
	if (afterInitialDraw) {
		afterInitialDraw();
	}
	processSessionInput(session);
	// FixedPrompt owns the successful-submit newline. EOF and the fallback
	// renderer have no such wrapper responsibility.
	if (session.eof || editorRedisplayHook == static_cast<EditorRedisplay*>(editorRedisplay) || !posix::isatty(posix::fileno(posix::outputStream()))) {
		std::fputc('\n', posix::outputStream());
		std::fflush(posix::outputStream());
	}
	if (session.eof) {
		return std::nullopt;
	}
	// Match the original history workflow: edits to entries left during navigation
	// survive submission, but the entry being submitted retains its original value.
	// The caller decides whether to append the submitted line and save history.
	for (auto& [pos, text] : session.historyEdits) {
		if (pos != session.historyPos && pos < history.size()) {
			history[pos] = std::move(text);
		}
	}
	return std::move(session.text);
}

/**
 * @brief Requests the terminal cursor position and extracts its row.
 *
 * Waits up to 100 ms and examines at most 4096 bytes. Preserves input bytes preceding the
 * response, or all collected bytes when no valid report is received, as typeahead.
 *
 * @return One-based row from a valid terminal response, or zero if unavailable.
 */
int editorQueryCursorRow() {
	if (!current || !posix::isatty(posix::kSTDIN_FILENO) || !posix::isatty(posix::fileno(posix::outputStream()))) {
		return 0;
	}
	sendControl("\033[6n");
	const auto deadline = steady_clock::now() + milliseconds(100);
	string bytes;
	int row = 0;
	while (bytes.size() < 4096) {
		const auto remaining = duration_cast<milliseconds>(deadline - steady_clock::now()).count();
		if (remaining <= 0) {
			break;
		}
		posix::pollfd fd{posix::kSTDIN_FILENO, posix::kPOLLIN, 0};
		const int ready = posix::poll(&fd, 1, static_cast<int>(remaining));
		if (ready < 0 && posix::error() == posix::kEINTR) {
			continue;
		}
		if (ready <= 0 || !(fd.revents & posix::kPOLLIN)) {
			break;
		}
		const int c = editorReadByte(posix::inputStream());
		if (c < 0) {
			break;
		}
		bytes += static_cast<char>(c);
		if (c != 'R') {
			continue;
		}
		row = extractCursorRow(bytes);
		if (row) {
			break;
		}
	}
	// Typeahead that precedes the report (or arrives when no report is sent)
	// belongs to the editor, not to the completion-list renderer.
	for (unsigned char c : bytes) {
		queued.push_back(c);
	}
	return row;
}

/**
 * @brief Discards all queued typeahead bytes.
 */
void editorDiscardPendingInput() noexcept {
	queued.clear();
}

/**
 * @brief Removes the oldest queued typeahead byte.
 *
 * @return Unsigned byte value, or -1 when the queue is empty.
 */
int editorTakePendingInput() noexcept {
	if (queued.empty()) {
		return - 1;
	}
	int c = queued.front();
	queued.pop_front();
	return c;
}
