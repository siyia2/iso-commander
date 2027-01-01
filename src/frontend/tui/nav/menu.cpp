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

/** @brief The fixed TrueColor gradient needs no runtime formatting. */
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
		const auto primary = promptColor(getTheme().prompt);
		std::string prompt;
		appendText(prompt, {primary, "Enter choice [1-", std::string_view(&last, 1), "]: ", UI::Palette::PromptBoldAlt});
		const auto input = editLineWithResize(prompt, drawMenu);
		if (!input || (*input)[0] == 27) {
			return;
		}
		if (input->size() == 1 && input->front() >= '1' && input->front() <= last) {
			dispatch(input->front() - '1');
		}
	}
}

/** @brief Clear the screen before handing control to the ISO selection session. */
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

/** @brief Draw and dispatch from the same descriptor table. The search prompt clears its own screen. */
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

	runSubmenu(static_cast<char>('0' + std::size(imageFormats)), drawMenu, [&](std::size_t index) {
		promptImageSearch(imageFormats[index], state);
	});
}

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

/** @brief Only request a redraw from this worker. The editor thread owns terminal output. */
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

/** @brief Post a deferred redraw so input and editor bindings remain on the UI thread. */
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
