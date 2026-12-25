// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file main.cpp
 * @brief Application startup, execution mode selection and resource cleanup.
 */

import std;
import isocmd.common.util.stringManipulation;
import isocmd.cli.automation;
import isocmd.tui.input.history;
import isocmd.common.platform.posix;
import isocmd.common.input.lineEditor.lineEditor;
import isocmd.tui.menu;
import isocmd.common.config.settings;
import isocmd.tui.config.settingsEditor;
import isocmd.common.infra.cancellation;
import isocmd.common.search.backend.imageCacheStore;
import isocmd.common.database.isoList;
import isocmd.common.infra.paths;
import isocmd.common.infra.refreshState;
import isocmd.common.infra.execMode;
import isocmd.common.infra.instanceLockState;
import isocmd.common.database.ops;
import isocmd.tui.search.prompts;
import isocmd.common.input.terminalControl;
import isocmd.common.input.lineEditor.keybindings;
import isocmd.common.input.lineEditor.completion;
import isocmd.common.threadpool.threadpool;
import isocmd.common.ui.display.promptResize;
import isocmd.common.ui.terminal.syncOutput;
import isocmd.common.ui.display.themes;
import isocmd.common.write2usb.state.draining;
import isocmd.common.converters.shared.imageFormat;

namespace fs = std::filesystem;

/**
 * @brief Prints the program version to stdout, bolded.
 *
 * @param version The version string to display.
 */
static void printVersionNumber(const std::string& version) {
	std::cout << UI::Palette::BoldReset << "Iso Commander v" << version << UI::Palette::Reset << "\n";
}

namespace {
	/**
	 * @brief Handles version queries and non-interactive commands.
	 * @return The command's exit code, or std::nullopt to start the interactive menu.
	 */
	std::optional<int> tryExecuteCliMode(int argc, char* argv[]) {
		const std::string arg1 = (argc >= 2) ? argv[1] : "";

		if (argc == 2 && (arg1 == "--version" || arg1 == "-v")) {
			printVersionNumber("8.0.124");
			return 0;
		}
		if (argc >= 2) {
			return handleCliOps(argc, argv);
		}
		return std::nullopt; // interactive mode
	}

	/**
	 * @brief Prepares application state, caches, line editor and signal handling.
	 * Ctrl+C is ignored at the main prompt; SIGTERM is handled by signalHandler.
	 */
	void initializeEnvironment() {
		GlobalState::isNonInteractive.store(false);

		// Generous reserves for future lists.
		isoListStore.reserve(1000);
		using Kind = ImageFormat;
		for (const auto kind : {Kind::Ccd, Kind::Mdf, Kind::Nrg, Kind::Daa,
		         Kind::Uif, Kind::B5i, Kind::Cdi, Kind::Pdi}) {
			imageCaches.entry(kind).files.reserve(1000);
		}

		setupLineEditorToIgnoreCtrlC();

		// Line editor completion behavior.
		editorCompletionDisplayHook = displayCompletionMatches;

		// Esc as universal exit handler; PgUp/PgDn as history navigation.
		editorBindKeySequence("\033", exit_handler);
		editorBindKeySequence("\033[5~", editorPreviousHistory);
		editorBindKeySequence("\033[6~", editorNextHistory);

		// Signal Handling
		std::signal(posix::kSIGINT, posix::ignoreSignal());
		std::signal(posix::kSIGTERM, signalHandler);

		paginationSet(GlobalState::configPath);
	}

	/**
	 * @brief Locks the supplied lock file so only one interactive instance can run.
	 * On failure, print a diagnostic and close the descriptor. The caller keeps
	 * the open descriptor on success; closing it releases the advisory lock.
	 */
	bool acquireSingleInstanceLock(int& lockFd, const PrintListTheme& c, const char* lockFile) {
		lockFd = posix::open(lockFile, posix::kO_CREAT | posix::kO_RDWR, 0666);
		posix::FileLock fl = { posix::kF_WRLCK, posix::kSEEK_SET, 0, 0, 0 };
		if (posix::fcntl(lockFd, posix::kF_SETLK, &fl) == -1) {
			std::cerr << c.indexA << "error: " << c.num
			          << "failed to setup transaction (unable to lock database)\n  "
			          << UI::Palette::BoldReset << "if you're sure isocmd isn't already running, you can remove '/tmp/isocmd.lock'\n"
			          << UI::Palette::Reset;
			posix::close(lockFd);
			return false;
		}
		return true;
	}

	/**
	 * @brief Conditionally launches the background database import thread.
	 *
	 * Starts background database synchronization if auto-updates are enabled and valid history paths exist.
	 *
	 * @param search Atomic boolean tracking whether user config updates require searching.
	 * @param importState Shared pointer managing background refresh state coordination.
	 * @param backgroundThreads Vector tracking active background worker threads.
	 */
	void initializeBackgroundImport(std::atomic<bool>& search,
		std::shared_ptr<RefreshState>& importState,
		std::vector<std::thread>& backgroundThreads) {
		if (search.load() && (!(isHistoryFileEmpty(GlobalState::historyFilePath) || !fs::is_regular_file(GlobalState::historyFilePath)))) {
			importState->workers.isImportRunning.store(true);
			backgroundThreads.emplace_back([importState, &search] {
				backgroundDatabaseImport(importState);
				search.store(false);
			});
		}
	}

	/**
	 * @brief Updates the main-menu status for background database imports.
	 * Starts a monitor only once for a running import, or a timed message when
	 * auto-update is enabled but no stored scan folders are available.
	 */
	void updateStatusLine(std::atomic<bool>& search,
		std::shared_ptr<RefreshState>& importState,
		std::atomic<bool>& messageActive,
		std::atomic<bool>& stopMessage,
		std::atomic<bool>& monitorThreadSpawned,
		std::vector<std::thread>& backgroundThreads,
		bool& messagePrinted,
		std::string& statusLine) {
		if (search.load() && !isHistoryFileEmpty(GlobalState::historyFilePath) &&
			importState && importState->workers.isImportRunning.load()) {
			statusLine.clear();
			appendText(statusLine, {UI::Palette::Dim,
				"[Auto-Update: running in the background...]\n", UI::Palette::Reset});
			messageActive = true;
			if (!monitorThreadSpawned.exchange(true)) {
				backgroundThreads.emplace_back(monitorAndClearMessage,
					importState, std::ref(messageActive),
					std::ref(stopMessage));
			}
		} else if ((search.load() && !messagePrinted) &&
			(isHistoryFileEmpty(GlobalState::historyFilePath) || !fs::is_regular_file(GlobalState::historyFilePath))) {
			statusLine.clear();
			appendText(statusLine, {UI::Palette::Dim,
				"[Auto-Update: no stored FolderPaths to scan...]\n", UI::Palette::Reset});
			messagePrinted = true;
			messageActive = true;
			backgroundThreads.emplace_back(clearMessageAfterTimeoutInMain, 4,
				importState, std::ref(messageActive),
				std::ref(stopMessage));
		}
	}

	/**
	 * @brief Routes the main-menu choice to browsing, conversion, database refresh,
	 * settings or exit.
	 */
	void dispatchMenuChoice(const std::string& choice,
		bool& exitProgram,
		std::atomic<bool>& isAtMain,
		std::atomic<bool>& isAtISOList,
		std::shared_ptr<RefreshState>& importState,
		std::vector<std::thread>& backgroundThreads) {
		if (choice == "1") {
			isAtMain.store(false);
			isAtISOList.store(false);
			showIsoManagementMenu(importState, backgroundThreads);
		} else if (choice.length() == 1) {
			switch (choice[0]) {
				case '2':
					isAtMain.store(false);
					isAtISOList.store(false);
					showConversionMenu(importState);
					break;
				case '3': {
					isAtMain.store(false);
					isAtISOList.store(false);
					refreshForDatabase();
					break;
				}
				case '4':
					isAtMain.store(false);
					isAtISOList.store(false);
					interactiveConfigEditor(GlobalState::configPath);
					break;
				case '5':
					exitProgram = true;
					clearScrollBuffer();
					break;
				default: break;
			}
		}
	}

	/**
	 * @brief Performs graceful cleanup and resource release upon application shutdown.
	 *
	 * Shuts down thread pools, signals background tasks to stop, notifies worker condition variables,
	 * joins all active threads, flushes terminal formatting, and releases/unlinks the single-instance lock file.
	 *
	 * @param lockFile Path of the instance lock used by this process.
	 * @param backgroundThreads Vector of background threads to join.
	 * @param importState Shared pointer managing refresh state flags.
	 * @param stopMessage Atomic flag signaling workers to terminate.
	 * @param lockFd File descriptor handle for the advisory lock.
	 */
	void cleanupAndExit(std::vector<std::thread>& backgroundThreads,
		std::shared_ptr<RefreshState>& importState,
		std::atomic<bool>& stopMessage,
		int lockFd,
		const char* lockFile) {
		// Publish the stop request under the mutex used by import waiters.
		{
			std::lock_guard lock(importState->workers.importMutex);
			importState->workers.stopImport = stopMessage = true;
		}
		importState->workers.importCV.notify_all();
		GlobalState::g_operationCancelled.store(true, std::memory_order_release);

		for (auto& t : backgroundThreads) {
			if (t.joinable()) {
				t.join();
			}
		}

		g_drainingManager.joinAll();
		// Producers and drain coordinators have finished using the pool.
		getStaticThreadPool().shutdown();

		std::cout << UI::Palette::Reset << std::flush;
		posix::close(lockFd);
		posix::unlink(lockFile);
	}
} // namespace

/**
 * @brief Entry point for isocmd, an ISO management and mounting utility.
 *
 * Reads the user config, dispatches command-line modes, acquires a
 * single-instance lock, configures signal handling, launches background
 * tasks (auto-update / database import), and enters the interactive menu
 * loop.
 *
 * Command-line modes:
 * - `-v` / `--version` : print version and exit.
 * - `mount` / `umount` / `unmount` : delegate to the mount/unmount handler.
 * - `c2iso` : non-interactive image -> ISO conversion
 *   (e.g. `isocmd c2iso -d2 ~/Games`).
 * - `w2usb` : non-interactive ISO-to-USB writer
 *   (e.g. `isocmd w2usb file.iso /dev/sdd`).
 * - No arguments : interactive TUI.
 *
 * The main menu prompt is wrapped in a @c ListResizeWatcher (via
 * @c editLineWithResize), so the menu (banner, status message, menu box) is
 * repainted when the terminal width changes while the prompt waits.
 *
 * @param argc Number of command-line arguments.
 * @param argv Array of null-terminated argument strings.
 * @return 0 on success, 1 on failure (e.g. lock acquisition failure).
 */
int main(int argc, char* argv[]) {
	editorInitializeLocale();

	// User-defined folder paths and settings.
	std::map<std::string, std::string> config = readUserConfigLists(GlobalState::configPath);

	// --- Version & Utility Command Dispatch ---
	if (auto cliExitCode = tryExecuteCliMode(argc, argv)) {
		return *cliExitCode;
	}

	// Application State Flags.
	//
	// Atomic booleans coordinating concurrency and UI state between the main
	// thread and background workers.
	std::atomic<bool> messageActive{false}, stopMessage{false}, monitorThreadSpawned{false};
	auto importState = std::make_shared<RefreshState>();
	std::atomic<bool>& isAtMain    = importState->refresh.isAtMain;
	std::atomic<bool>& isAtISOList = importState->refresh.isAtISOList;

	initializeEnvironment();

	// Single-instance lock.
	//
	// Acquires an exclusive advisory lock on /tmp/isocmd.lock; on failure,
	// prints a hint about the stale lock file and exits.
	const PrintListTheme c = getListColors();
#ifdef ISOCMD_TEST_PRIVATE_LOCK
	const char* sandbox = std::getenv("ISOCMD_TEST_SANDBOX");
	const char* home = std::getenv("HOME");
	if (!sandbox || !home || fs::path(home) != fs::path(sandbox) / "home") {
		return 1;
	}
	const std::string privateLock = (fs::path(sandbox) / "isocmd.lock").string();
	const char* lockFile = privateLock.c_str();
#else
	const char* lockFile = "/tmp/isocmd.lock";
#endif
	if (!acquireSingleInstanceLock(GlobalState::lockFileDescriptor, c, lockFile)) {
		return 1;
	}

	bool exitProgram = false;
	std::atomic<bool> search{readUserConfigUpdates(GlobalState::configPath)};

	std::vector<std::thread> backgroundThreads;

	// Shared state for background import coordination (isImportRunning,
	// stopImport, worker sync).
	RefreshHookScope refreshHook(importState);

	initializeBackgroundImport(search, importState, backgroundThreads);

	bool messagePrinted = false;

	// Main interactive loop.
	//
	// Displays the ASCII banner, background-task status, and menu, then
	// processes user input (menu options 1-5).
	while (!exitProgram) {
		// Prevent default line editor keybindings from interfering.
		editorBindKey('\f', ignoreEditorKeybinding);
		editorBindKey('\t', ignoreEditorKeybinding);

		GlobalState::g_operationCancelled.store(false);
		importState->refresh.pendingRefreshKind.store(PendingRefreshKind::None);
		isAtMain.store(true);
		isAtISOList.store(false);

		// Status-line logic (runs once per iteration, not on resize
		// repaints).
		//
		// Picks the background-task status to show and starts the helper
		// threads that later clear it:
		// 1. Auto-update running in the background (with a monitor thread).
		// 2. No stored folder paths available for scanning (one-time message).
		// The text is kept in @c statusLine; drawMain() only prints it.
		std::string statusLine;
		updateStatusLine(search, importState, messageActive, stopMessage,
			monitorThreadSpawned, backgroundThreads,
			messagePrinted, statusLine);

		// Draws the main menu screen: clear, banner, status line (while the
		// message is active), menu. Ends just after the menu's last line; the
		// blank line before the prompt comes from the caller / resize watcher.
		// Used for both the normal draw and the resize repaint; runs on the
		// Line editor thread and must not call editLine().
		auto drawMain = [&] {
			SyncOutput sync;
			clearScrollBuffer();
			printAsciiLogo();
			if (!statusLine.empty() && messageActive.load()) {
				std::cout << statusLine;
			}
			printMenu();
		};

		SyncOutput promptFrame;
		drawMain();
		std::cout << "\n";   // blank line before the prompt

		editorClearHistory();

		const LineEditorAndPromptTheme pt = getPromptTheme();
		std::string prompt;
		appendText(prompt, {pt.primary, "Enter choice [1-5]: ", pt.reset});
		EditorLine input = editLineWithResize(prompt, drawMain);

		// EOF (Ctrl+D)
		if (!input) {
			break;
		}

		// Menu dispatch.
		// - 1: Browse/select ISOs (showIsoManagementMenu)
		// - 2: Select image files for ISO conversion (showConversionMenu)
		// - 3: Refresh ISO database from filesystem
		// - 4: Settings editor
		// - 5: Exit
		dispatchMenuChoice(*input, exitProgram, isAtMain, isAtISOList,
			importState, backgroundThreads);
	}

	// Cleanup and Resource Release.
	//
	// Shut down the thread pool, signal background tasks to stop, and release
	// system locks.
	cleanupAndExit(backgroundThreads, importState, stopMessage,
		GlobalState::lockFileDescriptor, lockFile);
	return 0;
}
