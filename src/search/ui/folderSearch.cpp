// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file folderSearch.cpp
 * @brief Interactive folder searches and image discovery.
 */

module isocmd.search.ui.search;

import std;
import isocmd.converters.shared.imageFormat;
import isocmd.input.lineEditor.lineEditor;
import isocmd.infra.cancellation;
import isocmd.infra.imageCacheStore;
import isocmd.database.databaseOps;
import isocmd.input.history;
import isocmd.input.terminalControl;
import isocmd.input.lineEditor.editorKeybindings;
import isocmd.input.lineEditor.promptCompletion;
import isocmd.selection.selectEntry;
import isocmd.search.backend.imageSearchBackend;
import isocmd.search.backend.searchObservers;
import isocmd.ui.display.promptResize;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.cli.terminalSize;
import isocmd.ui.display.themes;
import isocmd.ops.opResults;
import isocmd.ui.info.verbose;
import isocmd.util.stringManipulation;
import isocmd.database.refreshReport;
import isocmd.platform.posix;
import isocmd.search.backend.isoTraversal;
import isocmd.threadpool.threadpool;
import isocmd.threadpool.workerGroup;
import isocmd.ui.interface.pausePrompts;

/**
 * @brief Saves the current line-editor completion hook for later restoration.
 */
SearchLineEditorGuard::SearchLineEditorGuard()
	: oldCompletion_(editorCompletionHook) {}

/**
 * @brief Restores line-editor state when leaving the directory-search prompt.
 *
 * Restores the saved completion hook, disables Tab completion, and restores
 * the form-feed key binding. Clears editor history, resets pagination, and
 * removes search-specific keybindings.
 */
SearchLineEditorGuard::~SearchLineEditorGuard() {

	editorCompletionHook = oldCompletion_;
	editorBindKey('\t', ignoreEditorKeybinding);
	editorBindKey('\f', editorInsertKey);
	editorClearHistory();
	resetLineEditorPagination();
	reset_custom_keybindingsForSearches();

}

/**
 * @brief Restore the search heading and submitted text above a report.
 */
void printRepaintedCallerPrompt(const std::string& header, const std::string& typedLine,
	const std::string& resetColor) {

	std::cout << header;

	// Make sure the typed line starts on a new line: find the last
	// visible character of the header, skipping trailing ANSI SGR
	// sequences (e.g. "\033[0m") and line editor's \001/\002 markers.
	std::size_t end = header.size();
	while (end > 0) {
		const char c = header[end - 1];
		if (c == '\001' || c == '\002') {
			--end;
			continue;
		}
		if (c == 'm') {
			const std::size_t esc = header.rfind('\033', end - 1);
			if (esc != std::string::npos && esc + 1 < end && header[esc + 1] == '[') {
				end = esc;
				continue;
			}
		}
		break;
	}
	if (end == 0 || header[end - 1] != '\n')
		std::cout << "\n";

	std::cout << UI::Palette::BoldReset << typedLine << resetColor << "\n";

}

namespace {
	using Paths = std::vector<std::string>;
	using Names = std::unordered_set<std::string>;

	void reportSearchError(std::string_view message, std::string_view detail) {
		const auto dt = getDatabaseTheme();
		pressEnterToContinueWithRepaint([&] {
			SyncOutput sync;
			std::cerr << "\n" << dt.red << message << detail << dt.reset << std::endl;
		});
	}

	void reportDatabaseError(const std::filesystem::filesystem_error& error) {
		reportSearchError("Unable to access ISO database: ", error.what());
	}

	bool searchStartFailed(const std::error_code& error) {
		if (!error) return false;
		reportSearchError("Unable to start search: ", error.message());
		return true;
	}

	struct SearchPrompt {
		const VerboseAndDatabaseTheme& theme;
		std::string header, typed;

		/**
		 * @brief Read a folder query, retaining the original line for resize repaints.
		 */
		EditorLine read(const std::string& prompt) {

			restoreLineEditorBuffer();
			header = promptHeaderForRepaint(prompt);
			auto line = editLineWithResize(prompt, [&] {
				SyncOutput sync;
				clearScrollBuffer();
				std::cout << header << "\n";
				repaintCompletionListing();
				std::cout << "\033[A";
			});
			if (!line) return std::nullopt;
			typed = std::move(*line);
			armPendingInputRestore();
			editorStartupHook = nullptr;
			auto input = trimWhitespace(typed);
			if (input == "\x1b") return std::nullopt;
			return input;

		}

		/**
		 * @brief Redraw the submitted folder prompt above the search report.
		 */
		void operator()() const {

			printRepaintedCallerPrompt(header, typed, theme.reset);

		}
	};

	/**
	 * @brief Configure cancellation, editing and completion for the next folder query.
	 */
	void prepareSearch() {

		enable_ctrl_d();
		setupSignalHandlerCancellations();
		setup_custom_keybindingsForSearches();
		editorCompletionHook = completeSpecialCommands;
		GlobalState::g_operationCancelled.store(false);
		RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = 1;
		clearScrollBuffer();

	}

	struct InputBlock {
		/**
		 * @brief Disable terminal input during traversal.
		 */
		InputBlock() {

			disableInput();

		}

		/**
		 * @brief Discard queued input and restore terminal editing after traversal.
		 */
		~InputBlock() {

			flushStdin();
			restoreInput();

		}
	};

	// Per-scan state outlives every traversal worker, including on submission failure.
	struct Scan {
		Paths roots;
		Names invalid, errors;
		std::atomic<std::size_t> total{0};
		std::mutex errorMutex;
		std::string history;
		std::optional<std::filesystem::filesystem_error> rootError;

		bool acceptRoot(const std::string& path, bool iso, Names& seen) {
			std::error_code ec;
			const auto status = std::filesystem::status(path, ec);
			if (iso && !std::filesystem::status_known(status)) {
				rootError.emplace("status", path, ec);
				return false;
			}
			if (!std::filesystem::is_directory(status)) {
				invalid.insert(path);
				return false;
			}
			if (!iso) {
				roots.push_back(path);
				return true;
			}
			auto normalized = normalizeIsoSearchPath(path);
			if (!normalized) {
				invalid.insert(path);
				return false;
			}
			if (seen.insert(*normalized).second) roots.push_back(std::move(*normalized));
			return true;
		}

		/**
		 * @brief Split the folder query and collect valid roots, rejected paths and history text.
		 */
		void parse(const std::string& input, bool iso) {

			Names seen;
			std::istringstream tokens(input);
			for (std::string path; std::getline(tokens, path, ';');) {
				if (iso)
					path = trimWhitespace(path);
				if (path.empty() || (!iso && !seen.insert(path).second)) continue;
				if (!acceptRoot(path, iso, seen)) {
					if (rootError) {
						roots.clear();
						history.clear();
						return;
					}
					continue;
				}
				if (!history.empty())
					history += ';';
				history += path;
			}

		}

		/**
		 * @brief Normalize and sort ISO roots, then suppress redundant descendants.
		 */
		void prepareIsoRoots(const std::string& input) {

			parse(input, true);
			if (!history.empty())
				editorAddHistory(history);
			std::sort(roots.begin(), roots.end());
			Paths filtered;
			for (auto& root : roots)
				if (filtered.empty() || !root.starts_with(filtered.back() + "/"))
					filtered.push_back(std::move(root));
			roots.swap(filtered);

		}

		/**
		 * @brief Build synchronized traversal error and cancellation callbacks for this scan.
		 */
		SearchObservers observers(const VerboseAndDatabaseTheme& dt, const std::string& label = {}) {

			return {
				.error =
					[this,
						prefix = label.empty() ? "\n" + dt.red + "Error: " : dt.red + "Error traversing path: ",
						reset = dt.reset](std::string_view path, std::string_view detail) {
						std::lock_guard lock(errorMutex);
						errors.insert(prefix + std::string(path) + " - " + std::string(detail) + reset);
					},
				.cancelled =
					[this, message = label.empty()
					                     ? "\n" + dt.yellow + "ISO search interrupted by user" + dt.reset
					                     : dt.yellow + label + " search interrupted by user\n\n" + dt.reset] {
						std::lock_guard lock(errorMutex);
						errors.clear();
						errors.insert(message);
					}};

		}

		/**
		 * @brief Submit one ISO traversal per root and wait before releasing the output buffers.
		 */
		void discover(Paths& files, const SearchPrompt& prompt) {

			auto& pool = getStaticThreadPool();
			std::mutex results;
			const auto callbacks = observers(prompt.theme);
			WorkerGroup<void> jobs(pool, roots.size());
			for (const auto& path : roots) {
				jobs.submit(
					[&, path] { discoverIsoFiles(path, files, total, results, -1, true, callbacks); });
			}

		}
	};

	void saveImageHistory(const Scan& scan, const VerboseAndDatabaseTheme& dt) {
		if (!scan.roots.empty()) {
			editorAddHistory(scan.history);
			if (auto error = saveHistory(HistoryKind::FolderPath))
				std::cerr << "\n\n" << dt.red << "Unable to access local database: "
				          << error->what() << dt.reset << std::endl;
		}
	}

	bool finishFolderInput(const Scan& scan) {
		if (scan.rootError) {
			reportDatabaseError(*scan.rootError);
			return false;
		}
		if (scan.roots.empty()) {
			if (scan.invalid.empty()) return false;
			GlobalState::g_operationCancelled.store(false);
		} else {
			std::cout << "\n";
			if (auto error = saveHistory(HistoryKind::FolderPath)) {
				reportDatabaseError(*error);
				return false;
			}
		}
		return true;
	}

	/**
	 * @brief Scan the submitted folders and report changes to the ISO database.
	 */
	void importFolders(const std::string& input, const SearchPrompt& prompt, bool& found) {

		Scan scan;
		Paths files;
		std::int64_t start;
		std::error_code startError;
		{
			InputBlock block;
			start = monotonicNowNs();
			scan.prepareIsoRoots(input);
			if (!scan.roots.empty()) {
				GlobalState::g_operationCancelled.store(false);
				startError = runSearchWithProgress([&] { scan.discover(files, prompt); }, scan.total, prompt);
			}
		}
		resetLineEditorPagination();
		if (searchStartFailed(startError) || !finishFolderInput(scan)) return;
		DatabaseRefreshResult result{files, scan.roots, scan.invalid, scan.errors, scan.total, found, start};
		std::signal(posix::kSIGINT, posix::ignoreSignal());
		disable_ctrl_d();
		const auto theme = getVerboseTheme();
		displayDatabaseRefreshReport(finalizeDatabaseRefresh(result), theme, prompt);

	}
}

/**
 * @brief Build the themed prompt for importing ISO paths into the database.
 */
static std::string constructDatabasePrompt(const VerboseAndDatabaseTheme& dt) {

	std::string prompt("\001");
	appendText(prompt, {dt.green, "\002FolderPaths\001", dt.blue, "\002 ↵ to search for ", dt.green,
						"\002.iso\001", dt.blue, "\002 entries and import into \001", dt.green,
						"\002local\001", dt.blue, "\002 DB, ? for help:\n\001", dt.reset, "\002"});
	return prompt;

}

/**
 * @brief Build the folder prompt for caching the selected image format in memory.
 */
static std::string buildSearchPrompt(const VerboseAndDatabaseTheme& dt, const std::string& fileExtension) {

	std::string prompt("\001");
	appendText(prompt, {dt.green, "\002FolderPaths\001", dt.blue, "\002 ↵ to search for \001", dt.orange,
						"\002", fileExtension, "\001", dt.blue, "\002 entries and cache in \001", dt.yellow,
						"\002RAM\001", dt.blue, "\002, ? for help:\n\001", dt.reset, "\002"});
	return prompt;

}

/**
 * @brief Run the interactive folder search and database import loop.
 */
void refreshForDatabase() {

	PendingLineEditorTextClearGuard pendingTextGuard;
	bool found = false;
	for (;;) {
		SyncOutput frame;
		prepareSearch();
		SearchLineEditorGuard guard;
		const auto dt = getDatabaseTheme();
		SearchPrompt prompt{dt, {}, {}};
		if (auto error = loadHistory(HistoryKind::FolderPath)) {
			reportDatabaseError(*error);
			continue;
		}
		auto input = prompt.read(constructDatabasePrompt(dt));
		if (!input) return;
		if (!dispatchIsoSearchCommand(*input, prompt))
			importFolders(*input, prompt, found);
	}

}

/**
 * @brief Collect search roots, populate the image cache and offer the discovered files for conversion.
 */
void promptImageSearch(const std::string& fileTypeChoice, std::shared_ptr<RefreshState> state) {

	PendingLineEditorTextClearGuard pendingTextGuard;

	const auto* info = imageInfoForKey(fileTypeChoice);
	const VerboseAndDatabaseTheme dt = getDatabaseTheme();

	if (!info) {
		std::cout
			<< dt.red
			<< "Invalid file type choice. Supported types: BIN/IMG, MDF, NRG, DAA/GBI, UIF, B5I/BWI, CDI, PDI"
			<< dt.reset << "\n";
		return;
	}

	const std::string& fileType = fileTypeChoice;
	const std::string fileExtension(info->extensions);
	const std::string formatLabel(info->label);

	std::vector<std::string> files;
	files.reserve(1000);

	for (;;) {
		SyncOutput frame;
		prepareSearch();
		SearchLineEditorGuard guard;
		SearchPrompt prompt{dt, {}, {}};
		if (auto error = loadHistory(HistoryKind::FolderPath)) {
			reportDatabaseError(*error);
			return;
		}
		auto input = prompt.read(buildSearchPrompt(dt, fileExtension));
		if (!input) return;
		if (input->find_first_not_of(" \t\n\r") == std::string::npos) continue;
		bool list = false;
		if (dispatchImageSearchCommand(*input, info->format, formatLabel, fileExtension, files, fileType, list,
				state, prompt))
			continue;

		Scan scan;
		scan.parse(*input, false);
		const auto start = monotonicNowNs();
		Names discovered;
		int previous = 0;
		const auto callbacks = scan.observers(dt, formatLabel);
		std::error_code startError;
		setupSignalHandlerCancellations();
		GlobalState::g_operationCancelled.store(false);
		{
			InputBlock block;
			auto discover = [&] {
				files = discoverAndCacheImageFiles(scan.roots, discovered, previous, info->format, callbacks,
					scan.total);
			};
			if (scan.roots.empty())
				discover();
			else
				startError = runSearchWithProgress(discover, scan.total, prompt);
			std::cout << '\n';
		}
		if (searchStartFailed(startError)) continue;
		saveImageHistory(scan, dt);
		const bool found = !discovered.empty();
		ImageSearchReportContext report{fileExtension, discovered, scan.invalid, scan.errors,
			scan.roots,    files,      found,        list,
			previous,      scan.total, start};
		verboseImageSearchResults(report, prompt);
		if (found && !files.empty() && !GlobalState::g_operationCancelled.load())
			selectForImageFiles(fileType, files, list, state);
	}

}
