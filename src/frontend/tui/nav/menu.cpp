// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file menu.cpp
 * @brief Interactive menu navigation and background refresh handling.
 */

/**
 * Renders and controls the interactive menus, including background status messages.
 */

module isocmd.frontend.tui.nav.menu;

import std;
import isocmd.backend.text.strings;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.frontend.tui.search.prompts;
import isocmd.frontend.util.editor.lineEditor;
import isocmd.backend.infra.refreshState;
import isocmd.backend.database.storage;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.util.editor.bindings.hotkeys;
import isocmd.frontend.tui.selection.select;
import isocmd.frontend.tui.list.loader;
import isocmd.frontend.util.prompts.resize;
import isocmd.frontend.util.terminal.syncOutput;
import isocmd.frontend.util.display.themes;

/**
 * @brief Renders the multi-colored ASCII art banner to the terminal.
 *
 * Writes eight rows of ASCII art to std::cout, one color per row, using
 * 24-bit TrueColor escapes for a vertical flame gradient (near-white heat at
 * the top, burnt maroon at the base). The fixed banner needs no runtime
 * color formatting or string allocations.
 */
void printAsciiLogo() {
	std::cout <<
		"\033[38;2;255;255;240m" R"((   (       )            )    *      *              ) (         ( )" "\n"
		"\033[38;2;255;248;150m" R"( )\ ))\ ) ( /(     (  ( /(  (  `   (  `    (     ( /( )\ )      )\ ) )" "\n"
		"\033[38;2;255;220;50m" R"((()/(()/( )\())    )\ )\()) )\))(  )\))(   )\    )\()(()/(  (  (()/( )" "\n"
		"\033[38;2;255;165;0m" R"( /(_)/(_)((_)\   (((_((_)\ ((_)()\((_)()((((_)( ((_)\ /(_)) )\  /(_)) )" "\n"
		"\033[38;2;240;80;0m" R"((_))(_))   ((_)  )\___ ((_)(_()((_(_()((_)\ _ )\ _((_(_))_ ((_)(_)) )" "\n"
		"\033[38;2;200;20;0m" R"(|_ _/ __| / _ \ ((/ __/ _ \|  \/  |  \/  (_)_\(_| \| ||   \| __| _ \ )" "\n"
		"\033[38;2;175;20;15m" R"( | |\__ \| (_) | | (_| (_) | |\/| | |\/| |/ _ \ | .` || |) | _||   / )" "\n"
		"\033[38;2;110;10;5m" R"(|___|___/ \___/   \___\___/|_|  |_|_|  |_/_/ \_\|_|\_||___/|___|_|_\ )" "\n"
		"\n\033[0m";
}

/**
 * @brief Repaint and dispatch single-digit submenu choices until EOF or Esc.
 */
static void runSubmenu(char last, auto drawMenu, auto dispatch, RefreshCoordination* isoState = nullptr) {
	while (true) {
		editorBindKey('\f', ignoreEditorKeybinding);
		editorBindKey('\t', ignoreEditorKeybinding);
		if (isoState) {
			isoState->isAtISOList.store(false);
		}

		SyncOutput promptFrame;
		drawMenu();
		std::cout << "\n";
		const auto theme = getPromptTheme();
		std::string prompt;
		appendText(prompt, {theme.primary, "Enter choice [1-", std::string_view(&last, 1), "]: ", theme.reset});
		const auto input = editLineWithResize(prompt, drawMenu);
		if (!input || (*input)[0] == 27) {
			return;
		}
		if (input->size() == 1 && input->front() >= '1' && input->front() <= last) {
			dispatch(input->front() - '1');
		}
	}
}

/**
 * @brief Displays the ISO management submenu and routes user input to file
 * operations.
 *
 * Renders a fixed six-operation menu (Mount, Umount, Delete, Move, Copy,
 * Write to USB) and dispatches single-digit choices (1-6) to
 * @c selectForIsoFiles with the corresponding operation string ("mount",
 * "umount", "rm", "mv", "cp", "write2usb"). Multi-character input is ignored
 * and the menu redraws.
 *
 * - @c isAtISOList is set to @c false on every iteration before drawing
 *   (default memory ordering).
 * - A null line editor return (Ctrl+D) or Esc breaks the loop.
 * - @c \\f and @c \\t are bound to no-ops each iteration so default line editor
 *   bindings cannot corrupt the menu.
 * - The menu is drawn by a lambda (@c drawMenu) that wraps output in
 *   @c SyncOutput and calls @c clearScrollBuffer() before each draw, so every
 *   draw (including resize repaints) starts from a cleared screen. The same
 *   lambda is passed to @c editLineWithResize(), so it repaints on
 *   terminal-width changes while the prompt waits. The lambda stops one line
 *   short of the blank line before the prompt: the loop body prints that line
 *   itself on the normal path, and the resize watcher prints it after a
 *   repaint.
 * - The prompt is rebuilt from @c getPromptTheme() every iteration, so a
 *   theme change is reflected on the next redraw.
 * - @c clearScrollBuffer() is called before each @c selectForIsoFiles
 *   dispatch.
 *
 * @param refreshState      Shared @c RefreshState forwarded to each
 *                          @c selectForIsoFiles call for import coordination.
 * @param backgroundThreads Forwarded to each @c selectForIsoFiles call for
 *                          background worker lifetime management.
 */
void showIsoManagementMenu(std::shared_ptr<RefreshState> refreshState,
	std::vector<std::thread>& backgroundThreads) {
	// Draws the menu box, ending on the line after it (NOT the blank line
	// before the prompt). Also used as the resize repaint; the blank line
	// comes from the caller / the watcher.
	auto drawMenu = [] {
		SyncOutput sync;
		clearScrollBuffer();

		std::cout << color << "+----------------------+\n"
		          << "|      ManageISO        |\n"
		          << "+----------------------+\n"
		          << "| 1. Mount             |\n"
		          << "+----------------------+\n"
		          << "| 2. Unmount           |\n"
		          << "+----------------------+\n"
		          << "| 3. Delete            |\n"
		          << "+----------------------+\n"
		          << "| 4. Move              |\n"
		          << "+----------------------+\n"
		          << "| 5. Copy              |\n"
		          << "+----------------------+\n"
		          << "| 6. Write             |\n"
		          << "+----------------------+" << "\n";
	};

	static constexpr const char* actions[]{"mount", "umount", "rm", "mv", "cp", "write2usb"};
	runSubmenu('6', drawMenu, [&](std::size_t index) {
		clearScrollBuffer();
		selectForIsoFiles(actions[index], backgroundThreads, refreshState);
	}, refreshState ? &refreshState->refresh : nullptr);
}

/**
 * @brief Displays the conversion submenu for transforming non-ISO disk images
 * to ISO format.
 *
 * Renders a fixed eight-tool menu (CCD2ISO++, DAA2ISO++, MDF2ISO++,
 * NRG2ISO++, UIF2ISO++, B5I2ISO++, CDI2ISO++, PDI2ISO++) and dispatches single-digit choices (1-8) to
 * @c promptImageSearch with the corresponding format string
 * ("bin", "daa", "mdf", "nrg", "uif", "b5i", "cdi", "pdi"). Multi-character input is ignored and
 * the menu redraws.
 *
 * - A null line editor return (Ctrl+D) or Esc breaks the loop.
 * - @c \\f and @c \\t are bound to no-ops each iteration.
 * - The menu is drawn by a lambda that wraps output in @c SyncOutput and
 *   calls @c clearScrollBuffer() before each draw, and is passed to
 *   @c editLineWithResize(), so it repaints on terminal-width changes while
 *   the prompt waits. The lambda stops one line short of the blank line
 *   before the prompt (the prompt has no leading newline): the loop body
 *   prints that line itself, and the resize watcher prints it after a
 *   repaint.
 * - The prompt is rebuilt from @c getPromptTheme() every iteration.
 * - Unlike @c showIsoManagementMenu, this function does NOT call @c clearScrollBuffer()
 *   before dispatching to @c promptImageSearch; clearing is
 *   left to the callee.
 *
 * @param state Shared @c RefreshState forwarded to each
 *              @c promptImageSearch call; not read directly here.
 */
void showConversionMenu(std::shared_ptr<RefreshState> state) {
	// Same layout rule as showIsoManagementMenu: ends one line short of the blank line.
	auto drawMenu = [] {
		SyncOutput sync;
		clearScrollBuffer();

		std::cout << color << "+------------------------+  \n"
		          << "|      Convert2ISO        |\n"
		          << "+------------------------+\n";
		char choice = '1';
		for (const auto& info : imageFormats) {
			std::cout << "| " << choice++ << ". " << info.menu
			          << "           |\n+------------------------+\n";
		}
	};

	runSubmenu('8', drawMenu, [&](std::size_t index) {
		promptImageSearch(std::string(imageFormats[index].key), state);
	});
}

/**
 * @brief Prints the primary application menu options.
 *
 * Emits a five-option box (ManageISO, Convert2ISO, ImportISO, Settings, Exit)
 * using the global @c color for the box border. Does not clear the screen,
 * does not flush explicitly, and does not add the blank line before the
 * prompt — callers (drawMainMenu and the resize watcher) own that spacing.
 */
void printMenu() {
	std::cout << color << "+----------------------+\n"
	          << "|      Main Menu        |\n"
	          << "+----------------------+\n"
	          << "| 1. ManageISO         |\n"
	          << "+----------------------+\n"
	          << "| 2. Convert2ISO       |\n"
	          << "+----------------------+\n"
	          << "| 3. ImportISO         |\n"
	          << "+----------------------+\n"
	          << "| 4. Settings          |\n"
	          << "+----------------------+\n"
	          << "| 5. Exit              |\n"
	          << "+----------------------+" << "\n";
}

/**
 * @brief Draws the main menu screen (clear, banner, menu).
 *
 * Wraps output in @c SyncOutput, clears the screen/scrollback via
 * @c clearScrollBuffer(), then calls @c printAsciiLogo() and @c printMenu().
 * Ends right after the menu's last line, so the caller (or the resize watcher)
 * supplies the blank line before the prompt. Shared by the main prompt's
 * resize repaint (@c editLineWithResize) and @c checkPendingRefresh().
 *
 * Must not call @c editLine() and must not block: it is invoked from the
 * resize-watcher and line editor event-hook contexts.
 */
void drawMainMenu() {
	SyncOutput sync;
	clearScrollBuffer();
	printAsciiLogo();
	printMenu();
}

namespace {
	/**
	 * Only the editor thread touches this borrowed callback context. The scope
	 * owns a shared reference; workers never access the bridge.
	 */
	const std::shared_ptr<RefreshState>* activeRefreshState = nullptr;

	/**
	 * @brief Consume a deferred redraw on the editor thread, never on a worker.
	 * Suppression leaves the request pending. Check the active screen again
	 * after consumption because a publisher's screen check can become stale.
	 * The separate resize hook and its cadence are unaffected.
	 */
	int checkPendingRefresh() {
		if (!activeRefreshState || !*activeRefreshState) {
			return 0;
		}
		const auto& state = *activeRefreshState;
		if (state->refresh.suppressPendingRefresh.load()) {
			return 0;
		}

		const auto kind = state->refresh.pendingRefreshKind.exchange(PendingRefreshKind::None);
		if (kind == PendingRefreshKind::None) {
			return 0;
		}
		if (kind == PendingRefreshKind::MainMenu && !state->refresh.isAtMain.load()) {
			return 0;
		}
		if (kind == PendingRefreshKind::IsoList && !state->refresh.isAtISOList.load()) {
			return 0;
		}

		if (kind == PendingRefreshKind::MainMenu) {
			SyncOutput sync;
			drawMainMenu();
			std::cout << "\n" << std::flush;
			redisplayPrompt();
		} else if (kind == PendingRefreshKind::IsoList) {
			removeNonExistentPathsFromDatabase();
			SyncOutput sync;
			if (!loadAndDisplayIso(state)) {
				// Dismiss the active editor after the empty-list notice.
				return editorSubmit(0, 0);
			}
			std::cout << "\n" << std::flush;
			redisplayPrompt();
		}
		return 0;
	}
} // namespace

/**
 * @brief Install the refresh callback for the active menu.
 */
RefreshHookScope::RefreshHookScope(const std::shared_ptr<RefreshState>& state)
	: state_(state), previousState_(activeRefreshState), previousHook_(editorEventHook) {
	activeRefreshState = &state_;
	editorEventHook = checkPendingRefresh;
}

/**
 * @brief Restore the editor hook that preceded this menu.
 */
RefreshHookScope::~RefreshHookScope() {
	editorEventHook = previousHook_;
	activeRefreshState = previousState_;
}

/**
 * @brief Observes background task completion and requests an asynchronous UI
 * refresh.
 *
 * Runs in a background thread and blocks until either the database import
 * finishes or the program signals shutdown (whichever comes first). Waking is
 * not the same as publishing: a refresh is requested only if the import has
 * actually completed, the program is not shutting down, a temporary status
 * message is currently visible, and the user is at the main menu. In that case
 * it publishes @c PendingRefreshKind::MainMenu via
 * @c state->refresh.pendingRefreshKind. On shutdown it wakes and returns
 * without publishing anything.
 *
 * The actual redraw — clearing the "Auto-Update" status line, re-rendering the
 * banner and menu, and restoring the user's input prompt via the line editor's
 * @c redisplayPrompt() — happens later, on the main thread,
 * in @c checkPendingRefresh. This function makes no line-editor calls and writes
 * nothing to the terminal, since the line editor is not thread-safe.
 *
 * @param state         Shared state with the import flag. The wait ends when
 *                      @c isImportRunning becomes false or @c stopSignal is
 *                      set; a refresh is published only in the former case.
 * @param messageActive Flag tracking whether the status message is visible;
 *                      the refresh is published only when this is true.
 * @param stopSignal    Abort monitoring during program exit. When set, the
 *                      function returns without publishing a refresh.
 */
void monitorAndClearMessage(std::shared_ptr<RefreshState> state, std::atomic<bool>& messageActive,
	std::atomic<bool>& stopSignal) {
	if (state) {
		std::unique_lock<std::mutex> lock(state->workers.importMutex);
		state->workers.importCV.wait(lock, [&] {
			return !state->workers.isImportRunning.load() || stopSignal.load();
		});
		// Keep the banner visible without delaying database completion or shutdown.
		state->workers.importCV.wait_for(lock, std::chrono::milliseconds(500), [&] {
			return stopSignal.load();
		});
	}
	if (state && !stopSignal.load() && messageActive.exchange(false) && state->refresh.isAtMain.load()) {
		state->refresh.pendingRefreshKind.store(PendingRefreshKind::MainMenu);
	}
}

/**
 * @brief Threaded worker that requests a status-message clear/redraw after a
 * delay.
 *
 * Sleeps for a given number of 500 ms ticks. After each tick it checks a stop
 * flag and returns early if it is set, so shutdown latency is bounded by one
 * tick (up to ~500 ms) rather than being immediate. If the full timeout
 * elapses without a stop, and no import is running, and a temporary message is
 * visible, and the user is at the main menu, it publishes
 * @c PendingRefreshKind::MainMenu via @c state->refresh.pendingRefreshKind so
 * @c checkPendingRefresh performs the actual redraw on the main thread. If a
 * stop is observed on the final tick, it returns without publishing. Makes no
 * line-editor calls and writes nothing to the terminal itself.
 *
 * @param timeoutTicks  Number of 500 ms ticks to wait before clearing
 *                      (e.g. 2 = 1s, 8 = 4s).
 * @param state         Shared state with the import flag; suppresses the
 *                      clear while an import is running.
 * @param messageActive Flag indicating a temporary message is visible; the
 *                      refresh is published only when this is true.
 * @param stopMessage   Stop flag checked after every 500 ms tick; when set,
 *                      the function returns early without publishing.
 */
void clearMessageAfterTimeoutInMain(int timeoutTicks,
	std::shared_ptr<RefreshState> state,
	std::atomic<bool>& messageActive,
	std::atomic<bool>& stopMessage) {
	int elapsed = 0;
	while (elapsed < timeoutTicks) {
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		elapsed++;
		if (stopMessage.load()) {
			return;
		}
	}
	if (state && !state->workers.isImportRunning.load()) {
		if (messageActive.exchange(false) && state->refresh.isAtMain.load()) {
			state->refresh.pendingRefreshKind.store(PendingRefreshKind::MainMenu);
		}
	}
}
