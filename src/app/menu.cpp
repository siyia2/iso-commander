// SPDX-License-Identifier: GPL-3.0-or-later

// Renders and controls the interactive menus, including background status messages.

import std;
import isocmd.input.lineEditor.lineEditor;
import isocmd.app.main;
import isocmd.core.sharedRefreshState;
import isocmd.input.terminalControl;
import isocmd.input.lineEditor.promptCompletion;
import isocmd.select.select;
import isocmd.ui.display.lineEditorResize;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.display.themes;

/**
 * @brief Renders the multi-colored ASCII art banner to the terminal.
 *
 * Writes eight rows of ASCII art to std::cout, one color per row, using
 * 24-bit TrueColor escapes for a vertical flame gradient (near-white heat at
 * the top, burnt maroon at the base). Each row is emitted with its own
 * rgb(...) escape; a final reset ("\033[0m") is appended after the last row,
 * followed by "\n\n". The function does not clear the screen and does not
 * flush explicitly (later std::endl/std::flush calls flush the stream).
 */
void print_ascii() {

	auto rgb = [](int r, int g, int b) -> std::string {

		return "\033[38;2;" + std::to_string(r) + ";" +
		       std::to_string(g) + ";" + std::to_string(b) + "m";

	};

	const std::string reset = "\033[0m";

	// True flame gradient sampled from real fire photography
	std::string rows[] = {
		rgb(255, 255, 240),  // row 0: near-white (hottest tips)
		rgb(255, 248, 150),  // row 1: pale lemon
		rgb(255, 220,  50),  // row 2: bright yellow
		rgb(255, 165,   0),  // row 3: orange
		rgb(240,  80,   0),  // row 4: red-orange
		rgb(200,  20,   0),  // row 5: bright red
		rgb(175,  20,  15),  // row 6: rich crimson
		rgb(110,  10,   5),  // row 7: burnt maroon
	};

	std::cout << rows[0] << R"((   (       )            )    *      *              ) (         ( )" << "\n";
	std::cout << rows[1] << R"( )\ ))\ ) ( /(     (  ( /(  (  `   (  `    (     ( /( )\ )      )\ ) )" << "\n";
	std::cout << rows[2] << R"((()/(()/( )\())    )\ )\()) )\))(  )\))(   )\    )\()(()/(  (  (()/( )" << "\n";
	std::cout << rows[3] << R"( /(_)/(_)((_)\   (((_((_)\ ((_)()\((_)()((((_)( ((_)\ /(_)) )\  /(_)) )" << "\n";
	std::cout << rows[4] << R"((_))(_))   ((_)  )\___ ((_)(_()((_(_()((_)\ _ )\ _((_(_))_ ((_)(_)) )" << "\n";
	std::cout << rows[5] << R"(|_ _/ __| / _ \ ((/ __/ _ \|  \/  |  \/  (_)_\(_| \| ||   \| __| _ \ )" << "\n";
	std::cout << rows[6] << R"( | |\__ \| (_) | | (_| (_) | |\/| | |\/| |/ _ \ | .` || |) | _||   / )" << "\n";
	std::cout << rows[7] << R"(|___|___/ \___/   \___\___/|_|  |_|_|  |_/_/ \_\|_|\_||___/|___|_|_\ )" << "\n\n" << reset;

}

// Forward declaration; definition and documentation live in selectIso.cpp.
void selectForIsoFiles(const std::string& operation,
    std::vector<std::thread>& backgroundThreads,
    std::shared_ptr<RefreshState> refreshState);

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
 *   dispatch (once per switch arm).
 *
 * @param refreshState      Shared @c RefreshState forwarded to each
 *                          @c selectForIsoFiles call for import coordination.
 * @param backgroundThreads Forwarded to each @c selectForIsoFiles call for
 *                          background worker lifetime management.
 */
void submenu1(std::shared_ptr<RefreshState> refreshState,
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

	while (true) {
		editorBindKey('\f', ignoreEditorKeybinding);
		editorBindKey('\t', ignoreEditorKeybinding);

		refreshState->isAtISOList.store(false);
		SyncOutput promptFrame;
		drawMenu();
		std::cout << "\n";   // blank line before the prompt

		const LineEditorAndPromptTheme pt = getPromptTheme();
		const std::string prompt = std::string(pt.primary) +
		                           "Enter choice [1-6]: " +
		                           std::string(pt.reset);

		EditorLine input = editLineWithResize(prompt, drawMenu);

		if (!input || (*input)[0] == 27) {
			break;
		}

		std::string choice(*input);
		if (choice.length() == 1) {
			switch (choice[0]) {
				case '1':
				    clearScrollBuffer();
					selectForIsoFiles("mount", backgroundThreads, refreshState);
					break;
				case '2':
				    clearScrollBuffer();
					selectForIsoFiles("umount", backgroundThreads, refreshState);
					break;
				case '3':
				    clearScrollBuffer();
					selectForIsoFiles("rm", backgroundThreads, refreshState);
					break;
				case '4':
				    clearScrollBuffer();
					selectForIsoFiles("mv", backgroundThreads, refreshState);
					break;
				case '5':
				    clearScrollBuffer();
					selectForIsoFiles("cp", backgroundThreads, refreshState);
					break;
				case '6':
				    clearScrollBuffer();
					selectForIsoFiles("write2usb", backgroundThreads, refreshState);
					break;
			}
		}
	}

}

// Forward declaration; definition and documentation live in the conversion
// prompt translation unit.
void promptSearchBinImgDaaMdfNrg(const std::string& fileTypeChoice, std::shared_ptr<RefreshState> state);

/**
 * @brief Displays the conversion submenu for transforming non-ISO disk images
 * to ISO format.
 *
 * Renders a fixed seven-tool menu (CCD2ISO++, DAA2ISO++, MDF2ISO++,
 * NRG2ISO++, UIF2ISO++, B5I2ISO++, CDI2ISO++, PDI2ISO++) and dispatches single-digit choices (1-8) to
 * @c promptSearchBinImgDaaMdfNrg with the corresponding format string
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
 * - Unlike @c submenu1, this function does NOT call @c clearScrollBuffer()
 *   before dispatching to @c promptSearchBinImgDaaMdfNrg; clearing is
 *   left to the callee.
 *
 * @param state Shared @c RefreshState forwarded to each
 *              @c promptSearchBinImgDaaMdfNrg call; not read directly here.
 */
void submenu2(std::shared_ptr<RefreshState> state) {

	// Same layout rule as submenu1: ends one line short of the blank line.
	auto drawMenu = [] {

		SyncOutput sync;
		clearScrollBuffer();

		std::cout << color << "+------------------------+  \n"
		          << "|      Convert2ISO        |\n"
		          << "+------------------------+\n"
		          << "| 1. CCD2ISO++           |\n"
		          << "+------------------------+\n"
		          << "| 2. DAA2ISO++           |\n"
		          << "+------------------------+\n"
		          << "| 3. MDF2ISO++           |\n"
		          << "+------------------------+\n"
		          << "| 4. NRG2ISO++           |\n"
		          << "+------------------------+\n"
		          << "| 5. UIF2ISO++           |\n"
		          << "+------------------------+\n"
		          << "| 6. B5I2ISO++           |\n"
		          << "+------------------------+\n"
		          << "| 7. CDI2ISO++           |\n"
		          << "+------------------------+\n"
		          << "| 8. PDI2ISO++           |\n"
		          << "+------------------------+" << "\n";

	};

	while (true) {
		editorBindKey('\f', ignoreEditorKeybinding);
		editorBindKey('\t', ignoreEditorKeybinding);

		SyncOutput promptFrame;
		drawMenu();
		std::cout << "\n";   // blank line before the prompt

		const LineEditorAndPromptTheme pt = getPromptTheme();
		const std::string prompt = std::string(pt.primary) +
		                           "Enter choice [1-8]: " +
		                           std::string(pt.reset);

		EditorLine input = editLineWithResize(prompt, drawMenu);

		if (!input || (*input)[0] == 27) {
			break;
		}

		std::string choice(*input);
		std::string operation;
		if (choice.length() == 1) {
			switch (choice[0]) {
				case '1':
				    operation = "bin";
					promptSearchBinImgDaaMdfNrg(operation, state);
					break;
				case '2':
				    operation = "daa";
					promptSearchBinImgDaaMdfNrg(operation, state);
					break;
				case '3':
				    operation = "mdf";
					promptSearchBinImgDaaMdfNrg(operation, state);
					break;
				case '4':
				    operation = "nrg";
					promptSearchBinImgDaaMdfNrg(operation, state);
					break;
				case '5':
				    operation = "uif";
					promptSearchBinImgDaaMdfNrg(operation, state);
					break;
				case '6':
				    operation = "b5i";
					promptSearchBinImgDaaMdfNrg(operation, state);
					break;
				case '7':
				    operation = "cdi";
					promptSearchBinImgDaaMdfNrg(operation, state);
					break;
				case '8':
				    operation = "pdi";
					promptSearchBinImgDaaMdfNrg(operation, state);
					break;
			}
		}
	}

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
 * @c clearScrollBuffer(), then calls @c print_ascii() and @c printMenu().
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
	print_ascii();
	printMenu();

}

namespace {

	// Only the editor thread touches this borrowed callback context. The scope
	// owns a shared reference; workers never access the bridge.
	const std::shared_ptr<RefreshState>* activeRefreshState = nullptr;

	/**
	 * Consume a deferred redraw on the editor thread, never on a worker.
	 * Suppression leaves the request pending. Check the active screen again
	 * after consumption because a publisher's screen check can become stale.
	 * The separate resize hook and its cadence are unaffected.
	 */
	int checkPendingRefresh() {

		if (!activeRefreshState || !*activeRefreshState) return 0;
		const auto& state = *activeRefreshState;
		if (state->suppressPendingRefresh.load()) return 0;

		const auto kind = state->pendingRefreshKind.exchange(PendingRefreshKind::None);
		if (kind == PendingRefreshKind::None) return 0;
		if (kind == PendingRefreshKind::MainMenu && !state->isAtMain.load()) return 0;
		if (kind == PendingRefreshKind::IsoList && !state->isAtISOList.load()) return 0;

		if (kind == PendingRefreshKind::MainMenu) {
			SyncOutput sync;
			drawMainMenu();
			std::cout << "\n" << std::flush;
			redisplayPrompt();
		} else if (kind == PendingRefreshKind::IsoList) {
			SyncOutput sync;
			loadAndDisplayIso(state->filteredFiles, state->isFiltered, state->listSubtype,
			                  state->umountMvRmBreak, state->pendingIndices, state->hasPendingProcess,
			                  state->currentPage, state->originalPage, state);
			std::cout << "\n" << std::flush;
			redisplayPrompt();
		}
		return 0;

	}

} // namespace

RefreshHookScope::RefreshHookScope(const std::shared_ptr<RefreshState>& state)
    : state_(state), previousState_(activeRefreshState), previousHook_(editorEventHook) {
	activeRefreshState = &state_;
	editorEventHook = checkPendingRefresh;
}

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
 * @c state->pendingRefreshKind. On shutdown it wakes and returns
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
		std::unique_lock<std::mutex> lock(state->importMutex);
		state->importCV.wait(lock, [&] {

			return !state->isImportRunning.load() || stopSignal.load();

		});
	}
	if (state && messageActive.load() && !stopSignal.load() && state->isAtMain.load()) {
		messageActive.store(false);
		state->pendingRefreshKind.store(PendingRefreshKind::MainMenu);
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
 * @c PendingRefreshKind::MainMenu via @c state->pendingRefreshKind so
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
		if (stopMessage.load()) return;
	}
	if (state && !state->isImportRunning.load()) {
		if (messageActive.load() && state->isAtMain.load()) {
			messageActive.store(false);
			state->pendingRefreshKind.store(PendingRefreshKind::MainMenu);
		}
	}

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
