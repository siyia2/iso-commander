// SPDX-License-Identifier: GPL-3.0-or-later

// Keeps the current list and prompt aligned when the terminal is resized.

module isocmd.ui.display.lineEditorResize;

import std;
import isocmd.platform.posix;
import isocmd.input.lineEditor.lineEditor;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.cli.termSize;

namespace {

	// Render terminal cells rather than bytes. Escape controls in the editable
	// buffer so bracketed pastes cannot create extra rows or inject ANSI codes.
	/// One display unit with its source byte length, terminal width and starting column.
	struct InputCell {
		std::size_t length, width, column;
		std::string text;
	};

	/**
	 * @brief Decodes one input character into a safe terminal display cell.
	 *
	 * Control bytes use caret notation; invalid, incomplete or nonprintable
	 * multibyte characters are replaced with a question mark.
	 *
	 * @param input Source text.
	 * @param pos Byte offset of the next character (within input).
	 * @param column Starting terminal column of the cell.
	 * @param state Multibyte conversion state, updated during decoding.
	 * @return Display text, consumed bytes, width and starting column.
	 */
	InputCell inputCell(std::string_view input, std::size_t pos,
	                    std::size_t column, std::mbstate_t& state) {

		const auto c = static_cast<unsigned char>(input[pos]);
		if (c < 32 || c == 127) {
			state = {};
			return {1, 2, column, {'^', static_cast<char>(c ^ 64)}};
		}
		wchar_t wc{};
		const auto len = std::mbrtowc(&wc, input.data() + pos, input.size() - pos, &state);
		if (len == static_cast<std::size_t>(-1) || len == static_cast<std::size_t>(-2) || !len) {
			state = {};
			return {1, 1, column, "?"};
		}
		const int width = posix::wcwidth(wc);
		if (width < 0) return {len, 1, column, "?"};
		return {len, static_cast<std::size_t>(width), column,
		        std::string(input.substr(pos, len))};

	}

	/// Decoded input cells, cursor boundary index and total terminal width.
	struct InputLayout {
		std::vector<InputCell> cells;
		std::size_t cursor = 0;
		std::size_t width = 0;
	};

	/**
	 * @brief Measures the editable buffer and maps its byte cursor to a cell boundary.
	 * @param input Complete editable input.
	 * @param point Cursor byte offset within the buffer.
	 * @return Cell layout with cumulative widths and cursor index.
	 */
	InputLayout measureInput(std::string_view input, std::size_t point) {

		InputLayout layout;
		std::mbstate_t state{};
		for (std::size_t pos = 0; pos < input.size();) {
			auto cell = inputCell(input, pos, layout.width, state);
			pos += cell.length;
			layout.width += cell.width;
			if (pos <= point) layout.cursor = layout.cells.size() + 1;
			layout.cells.push_back(std::move(cell));
		}
		return layout;

	}

	// Strip the line editor's nonprinting delimiters but keep the ANSI styling. If
	// the prompt alone is too wide, shorten it to leave space for the input.
	/**
	 * @brief Fits the prompt label within a terminal-column budget.
	 * @param prompt Label with optional nonprinting delimiters around styling.
	 * @param budget Maximum number of visible terminal columns.
	 * @return Renderable label and its visible width; styling is reset on clipping.
	 */
	std::pair<std::string, std::size_t> fitPrompt(std::string_view prompt, std::size_t budget) {

		std::string out;
		std::size_t width = 0;
		std::mbstate_t state{};
		for (std::size_t pos = 0; pos < prompt.size();) {
			if (prompt[pos] == '\001') {
				const auto end = prompt.find('\002', pos + 1);
				if (end == std::string_view::npos) break;
				out.append(prompt.substr(pos + 1, end - pos - 1));
				pos = end + 1;
				continue;
			}
			if (prompt[pos] == '\002') { ++pos; continue; }
			auto cell = inputCell(prompt, pos, width, state);
			if (cell.width > budget - width) {
				out += "\033[0m";
				break;
			}
			out += cell.text;
			width += cell.width;
			pos += cell.length;
		}
		return {std::move(out), width};

	}

	/**
	 * @brief Resolves a cell boundary to its terminal column.
	 * @param layout Measured input layout.
	 * @param index Cell index; the end boundary maps to the total width.
	 * @return Column offset relative to the beginning of the input.
	 */
	std::size_t columnAt(const InputLayout& layout, std::size_t index) {
		return index < layout.cells.size() ? layout.cells[index].column : layout.width;
	}

	/// Half-open range of visible input cells and left/right clipping indicators.
	struct InputWindow { std::size_t first, last; bool left, right; };

	// Avoid a visually empty edge after the overflow marker when clipping
	// starts on a space. Never skip the cursor or change the line-editor buffer.
	/**
	 * @brief Skips leading spaces at a clipped edge without passing the cursor.
	 * @param layout Measured input layout.
	 * @param first Proposed first visible cell.
	 * @return Adjusted first cell, or the original index if no suitable cell follows.
	 */
	std::size_t skipClippedSpaces(const InputLayout& layout, std::size_t first) {

		if (!first) return first;
		auto next = first;
		while (next < layout.cursor && layout.cells[next].text == " ") ++next;
		if (next < layout.cells.size() && layout.cells[next].text != " ") return next;
		return first;

	}

	/**
	 * @brief Selects a horizontal input viewport around the current cursor.
	 *
	 * Reuses the previous viewport when possible and accounts for the cursor
	 * and overflow markers when choosing visible cells.
	 *
	 * @param layout Measured input layout.
	 * @param budget Available terminal columns for the input row.
	 * @param previous Previous first visible cell index.
	 * @return Visible cell range and clipping indicators.
	 */
	InputWindow inputWindow(const InputLayout& layout, std::size_t budget, std::size_t previous) {

		if (layout.width < budget) return {0, layout.cells.size(), false, false};
		std::size_t first = std::min(previous, layout.cursor);
		const auto cursorCol = columnAt(layout, layout.cursor);
		// Reserve space for the cursor and for both overflow indicators.
		while (first < layout.cursor && cursorCol - columnAt(layout, first) + 2 >= budget)
			++first;
		// Recover more of the prefix when widening or returning towards the start.
		while (first && layout.width - columnAt(layout, first - 1) + 2 < budget)
			--first;
		first = skipClippedSpaces(layout, first);
		const bool left = first != 0;
		const auto room = budget - static_cast<std::size_t>(left);
		std::size_t last = first;
		const auto startCol = columnAt(layout, first);
		while (last < layout.cells.size() && columnAt(layout, last + 1) - startCol < room)
			++last;
		return {first, last, left, last < layout.cells.size()};

	}

	/**
	 * @brief Appends visible input cells and the right overflow marker, if needed.
	 * @param out Destination rendering buffer.
	 * @param layout Measured input layout.
	 * @param window Selected horizontal viewport.
	 */
	void appendWindow(std::string& out, const InputLayout& layout, const InputWindow& window) {

		for (std::size_t i = window.first; i < window.last; ++i) out += layout.cells[i].text;
		if (window.right) out += "»";

	}

	/**
	 * @brief Scoped single-row prompt renderer with horizontal input scrolling.
	 *
	 * Retains the viewport across redraws and restores the previous redisplay
	 * hook on destruction when terminal rendering was enabled.
	 */
	struct FixedPrompt {
		EditorRedisplay* previous = editorRedisplayHook;
		std::size_t first = 0;
		bool initial = true;
		bool enabled = false;

		FixedPrompt();
		~FixedPrompt();
		void draw();
		EditorLine read(const std::string& prompt);
	};

	/// Current fixed prompt, used by redisplay callbacks on the editor thread.
	FixedPrompt* activePrompt = nullptr;

	/// Redisplays the active fixed prompt when installed as the editor hook.
	void fixedPromptRedisplay() {
		if (activePrompt) activePrompt->draw();
	}

	/// Enables fixed-row rendering on terminal output while preserving custom hooks.
	FixedPrompt::FixedPrompt() {
		// Keep the live Filter preview hook in charge of list repainting.
		// It delegates the actual input row to redisplayPrompt().
		if (!posix::isatty(posix::kSTDOUT_FILENO)) return;
		enabled = true;
		activePrompt = this;
		if (previous == editorRedisplay) editorRedisplayHook = fixedPromptRedisplay;
	}

	/// Restores the saved redisplay hook and clears the active prompt pointer.
	FixedPrompt::~FixedPrompt() {
		if (!enabled) return;
		editorRedisplayHook = previous;
		activePrompt = nullptr;
	}

	/**
	 * @brief Reads a line using the current prompt renderer.
	 * @param prompt Prompt supplied to the native line editor.
	 * @return Editor result; a submitted line receives its terminating newline
	 *         here when fixed-row rendering is enabled.
	 */
	EditorLine FixedPrompt::read(const std::string& prompt) {

		EditorLine line = editLine(prompt, SyncOutput::commitPending);
		// The native backend leaves the successful-submit newline to this
		// renderer. EOF already emits its newline.
		if (enabled && line) {
			std::FILE* stream = posix::outputStream();
			std::fputc('\n', stream);
			std::fflush(stream);
		}
		return line;

	}

	// Emit any multiline header only on the initial redisplay.
	/**
	 * @brief Emits the multiline header once and extracts the final prompt row.
	 * @param stream Terminal output stream.
	 * @param initial Whether this is the initial redisplay; cleared before returning.
	 * @return View of the final prompt row in the editor's prompt buffer.
	 */
	std::string_view displayPromptTail(std::FILE* stream, bool& initial) {

		const std::string_view prompt(editorPrompt ? editorPrompt : "");
		const auto split = prompt.rfind('\n');
		const auto tail = split == std::string_view::npos ? 0 : split + 1;
		if (initial && tail) {
			for (const char c : prompt.substr(0, tail))
				if (c != '\001' && c != '\002') std::fputc(c, stream);
		}
		initial = false;
		return prompt.substr(tail);

	}

	/**
	 * @brief Builds a single-row repaint with overflow markers and cursor positioning.
	 * @param label Fitted, styled prompt label.
	 * @param labelWidth Visible terminal width of the label.
	 * @param layout Measured input layout.
	 * @param window Selected horizontal viewport.
	 * @return Terminal output including line clearing and cursor movement sequences.
	 */
	std::string renderInputLine(const std::string& label, std::size_t labelWidth,
	                            const InputLayout& layout, const InputWindow& window) {

		std::string out = "\r" + label;
		if (window.left) out += "«";
		appendWindow(out, layout, window);
		out += "\033[K\r";
		const auto cursor = labelWidth + static_cast<std::size_t>(window.left) +
		    columnAt(layout, layout.cursor) - columnAt(layout, window.first);
		if (cursor) out += "\033[" + std::to_string(cursor) + "C";
		return out;

	}

	/**
	 * @brief Redraws the prompt and input for the current terminal dimensions.
	 *
	 * Uses 80 columns when the width is unknown, clears the row on very narrow
	 * terminals, and avoids the rightmost column to prevent automatic wrapping.
	 * The editor's input buffer and cursor offset are not modified.
	 */
	void FixedPrompt::draw() {

		const auto size = terminalSize();
		const auto cols = size.cols ? size.cols : 80;
		std::FILE* stream = posix::outputStream();
		SyncOutput sync;
		if (cols < 4) {
			std::fputs("\r\033[K", stream);
			std::fflush(stream);
			return;
		}
		// Never write in the rightmost terminal column (autowrap boundary).
		const auto usable = cols - 1;
		const auto prompt = displayPromptTail(stream, initial);
		const auto [label, labelWidth] = fitPrompt(prompt, usable > 4 ? usable - 4 : 0);
		const std::string_view input(editorLineBuffer ? editorLineBuffer : "", static_cast<std::size_t>(editorBufferEnd));
		const auto layout = measureInput(input, static_cast<std::size_t>(editorCursor));
		const auto window = inputWindow(layout, usable - labelWidth, first);
		first = window.first;
		const auto out = renderInputLine(label, labelWidth, layout, window);
		std::fwrite(out.data(), 1, out.size(), stream);
		std::fflush(stream);

	}

} // namespace

/// Redraws the fixed prompt when active, otherwise delegates to the native editor.
void redisplayPrompt() {

	if (activePrompt) activePrompt->draw();
	else editorRedisplay();

}

/**
 * @brief Wraps @c editLine() with an optional @ref ListResizeWatcher and
 *        temporary Tab-completion control.
 *
 * Runs @p repaint (on the calling thread, from the line editor's resize hook) whenever
 * the terminal size changes while the prompt waits. The watcher is stopped
 * and the previous @c editorResizeHook restored before this returns.
 *
 * The native editor's own resize handling (@c editorCatchSigwinch) is
 * disabled for the watcher's lifetime to avoid duplicate prompt redraws.
 * The previous value is restored on every exit path, including exceptions
 * from the watcher constructor.
 *
 * The ordinary prompt stays fixed while its editable input scrolls horizontally.
 * The full line-editor buffer is retained. The live Filter preview retains its
 * own redisplay hook and delegates the input row to the same renderer.
 *
 * Optionally disables Tab completion for the duration of the line editor call.
 * When Tab completion is disabled, Tab does not invoke completion or display
 * matching entries.
 * The previous Tab key binding and @c editorCompletionHook are
 * saved and automatically restored afterward, leaving other line-editor prompts
 * unaffected.
 *
 * If @p repaint is empty, no list resize watcher is installed. The native
 * editor handles ordinary prompt-only resizes through its own event-driven
 * mechanism (with fallback polling) unless another watcher owns them.
 * Tab-completion control is still applied when requested.
 *
 * @param prompt               Prompt passed to @c editLine() (may contain
 *                             \001/\002 markers).
 * @param repaint              Repaint callback (see @ref ListResizeWatcher
 *                             for the contract). Empty means no resize watcher.
 * @param disableTabCompletion Set to true to temporarily disable Tab completion;
 *                             defaults to false.
 *
 * @return The submitted line, or no value on EOF
 *         (Ctrl+D).
 */
EditorLine editLineWithResize(
    const std::string& prompt,
    ListResizeWatcher::Repaint repaint,
    bool disableTabCompletion) {

	// Use the actual terminal width, including changes between prompts.
	const TermSize size = terminalSize();
	if (size.rows && size.cols) {
		editorSetScreenSize(static_cast<int>(size.rows), static_cast<int>(size.cols));
	}

	FixedPrompt fixedPrompt;

	// Save and restore the Tab binding and completion callbacks.
	/// Scoped restoration of the editor's Tab binding and completion hook.
	struct TabCompletionGuard {
		EditorCommand* tabBinding;
		EditorCompletion* attemptedCompletion;

		TabCompletionGuard()
		    : tabBinding(editorKeySequenceHandler("\t")),
		      attemptedCompletion(editorCompletionHook) {}

		~TabCompletionGuard() {

			editorCompletionHook = attemptedCompletion;
			editorBindKey('\t', tabBinding);

		}

		TabCompletionGuard(const TabCompletionGuard&) = delete;
		TabCompletionGuard& operator=(const TabCompletionGuard&) = delete;
	};

	std::unique_ptr<TabCompletionGuard> tabGuard;

	if (disableTabCompletion) {
		tabGuard = std::make_unique<TabCompletionGuard>();

		editorCompletionHook = nullptr;
		editorBindKey('\t', [](int, int) -> int {

			return 0;

		});
	}

	if (!repaint) {
		return fixedPrompt.read(prompt);
	}

	/// Temporarily disables native resize handling while the list watcher owns it.
	struct SigwinchGuard {
		int saved;

		SigwinchGuard() : saved(editorCatchSigwinch) {

			editorCatchSigwinch = 0;

		}

		~SigwinchGuard() {

			editorCatchSigwinch = saved;

		}

		SigwinchGuard(const SigwinchGuard&) = delete;
		SigwinchGuard& operator=(const SigwinchGuard&) = delete;
	} guard;

	ListResizeWatcher watcher(std::move(repaint));
	return fixedPrompt.read(prompt);

}

// ------------------------------------------------------------------------- //
// ListResizeWatcher                                                         //
// ------------------------------------------------------------------------- //

/**
 * @brief State for the SIGWINCH-driven resize watcher.
 *
 * The signal handler sets a lock-free flag, wakes the editor through a
 * nonblocking pipe, and forwards to the previous handler if installed.
 * Terminal output and editor operations happen in @ref tick on the UI thread,
 * where the editor buffer and cursor state are safe to touch.
 */
struct ListResizeWatcher::Impl {
	/// Stores the repaint callback and captures the initial terminal dimensions.
	explicit Impl(Repaint r) : repaint(std::move(r)), last(terminalSize()) {}

	Repaint           repaint;
	TermSize          last;                     // last dimensions we repainted for (main thread only)
	EditorRedisplay* prevHook = nullptr;         // resize hook installed before ours
	int               prevWakeFd = -1;           // previous borrowed wake descriptor

	/// Runs from the line editor's resize hook on the main thread. Repaints the list
	/// after a resize, updates the line editor's screen dimensions, and restores the prompt.
	void tick();
};

namespace {

	/// Atomically set from the signal handler, cleared on the main thread.
	std::atomic<bool> g_winch{false};
	static_assert(std::atomic<bool>::is_always_lock_free && std::atomic<int>::is_always_lock_free);

	// Keep the pipe for the process lifetime: a signal handler already running
	// on another thread must never write to a closed or recycled descriptor.
	// CLOEXEC prevents inheritance by executed programs. No per-prompt FDs.
	int g_resizeReadFd = -1;
	std::atomic<int> g_resizeWriteFd{-1};

	/// Creates the shared nonblocking notification pipe on first use.
	void ensureResizePipe() {

		if (g_resizeReadFd >= 0) return;
		int fds[2];
		if (posix::pipe2(fds, posix::kO_NONBLOCK | posix::kO_CLOEXEC) != 0) return;
		g_resizeReadFd = fds[0];
		g_resizeWriteFd.store(fds[1], std::memory_order_release);

	}

	/// Marks a resize pending and wakes the editor (safe from a signal handler).
	void notifyResize() noexcept {

		const int savedErrno = posix::error();
		g_winch.store(true, std::memory_order_relaxed);
		const int fd = g_resizeWriteFd.load(std::memory_order_acquire);
		if (fd >= 0) {
			const char byte = 1;
			posix::ssize_t result;
			do {
				result = posix::write(fd, &byte, 1);
			} while (result < 0 && posix::error() == posix::kEINTR);
			// EAGAIN means the pipe is already readable; no wakeup is lost.
		}
		posix::error() = savedErrno;

	}

	/// Handler installed before ours; preserve its behavior while watching resizes.
	posix::SignalAction g_prevWinch {};
	/// Whether the list watcher's SIGWINCH handler was installed successfully.
	bool             g_winchInstalled = false;

	/// Active watcher used by the line editor resize hook. Accessed only on the
	/// thread running line editor; set during construction and cleared by stop().
	ListResizeWatcher::Impl* g_activeListWatcher = nullptr;

	/**
	 * @brief Wakes the editor on SIGWINCH and forwards to a prior custom handler.
	 * @param sig Delivered signal number.
	 * @param info Signal information supplied by the kernel.
	 * @param ctx Signal context supplied by the kernel.
	 */
	extern "C" void onWinch(int sig, posix::siginfo_t* info, void* ctx) {

		notifyResize();
		if (posix::signalHandler(g_prevWinch) == posix::defaultSignal() || posix::signalHandler(g_prevWinch) == posix::ignoreSignal()) return;
		if (g_prevWinch.sa_flags & posix::kSA_SIGINFO) {
			if (posix::signalAction(g_prevWinch)) posix::signalAction(g_prevWinch)(sig, info, ctx);
		} else {
			posix::signalHandler(g_prevWinch)(sig);
		}

	}

	/// Handles pending resize repainting independently of background refreshes.
	void listResizeHook() {

		if (g_activeListWatcher) g_activeListWatcher->tick();

	}

} // namespace

void ListResizeWatcher::Impl::tick() {

	// Atomically check if true and reset to false in a single instruction.
	// If a signal arrives during processing, exchange() will leave/set it to true
	// so a subsequent tick catches it.
	const bool pending = g_winch.exchange(false, std::memory_order_relaxed);
	if (g_winchInstalled && !pending) return;

	const TermSize sz = terminalSize();
	if (sz.cols == 0 || sz.rows == 0) return;
	if (sz.cols == last.cols && sz.rows == last.rows) return;
	last = sz;

	// Keep the line editor's horizontal viewport in sync with the dimensions used by the list renderer.
	editorSetScreenSize(static_cast<int>(sz.rows), static_cast<int>(sz.cols));

	// The repaint callback performs the normal list display step. Prevent
	// exceptions from propagating through the editor event loop.
	SyncOutput sync;
	try { repaint(); } catch (...) {}

	// Leave a blank line after the list, then let line editor redraw the prompt
	// and the current input, including its cursor position.
	std::cout << '\n' << std::flush;
	// FixedPrompt redraws only the final line, after repaint() prints the header.

	redisplayPrompt();

}

/**
 * @brief Installs the list resize hook and SIGWINCH notification mechanism.
 *
 * Saves the previous editor hook and wake descriptor, uses a shared
 * process-lifetime self-pipe, and queues an initial resize check. A second
 * simultaneous list watcher violates the single-instance invariant and
 * terminates the process.
 *
 * @param repaint Callback that repaints the list on the editor thread.
 */
ListResizeWatcher::ListResizeWatcher(Repaint repaint)
    : impl_(std::make_unique<Impl>(std::move(repaint))) {

	// Only one watcher may be active at a time: resize hook and signal state are process-global.
	if (g_activeListWatcher != nullptr) std::terminate();

	impl_->prevHook = editorResizeHook;
	impl_->prevWakeFd = editorResizeWakeFd;
	ensureResizePipe();
	g_activeListWatcher = impl_.get();
	editorResizeHook = listResizeHook;

	posix::SignalAction sa {};
	posix::signalAction(sa) = onWinch;
	sa.sa_flags = posix::kSA_SIGINFO | posix::kSA_RESTART;
	posix::sigemptyset(&sa.sa_mask);
	g_winchInstalled = (posix::sigaction(posix::kSIGWINCH, &sa, &g_prevWinch) == 0);
	// Catch a size change between the initial size query and handler installation.
	editorResizeWakeFd = g_winchInstalled ? g_resizeReadFd : -1;
	notifyResize();

}

/// Stops resize watching and restores the state owned by this watcher.
ListResizeWatcher::~ListResizeWatcher() {

	stop();

}

/**
 * @brief Stops the active watcher and restores the preceding signal handler.
 *
 * Restores the saved editor hook and wake descriptor only if the hook still
 * belongs to this watcher. Repeated calls are harmless; the shared pipe is
 * retained for the process lifetime.
 */
void ListResizeWatcher::stop() {

	if (!impl_ || g_activeListWatcher != impl_.get()) return;

	if (g_winchInstalled) {
		posix::sigaction(posix::kSIGWINCH, &g_prevWinch, nullptr);
		g_winchInstalled = false;
	}

	g_activeListWatcher = nullptr;
	// Only undo our own installation; leave it alone if someone replaced the hook since.
	if (editorResizeHook == listResizeHook) {
		editorResizeHook = impl_->prevHook;
		editorResizeWakeFd = impl_->prevWakeFd;
	}

}
