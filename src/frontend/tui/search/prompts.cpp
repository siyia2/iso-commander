// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file prompts.cpp
 * @brief Interactive search prompts and orchestration of ISO imports
 *        and image discovery.
 */

module isocmd.frontend.tui.search.prompts;

import std;
import isocmd.backend.text.sort;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.frontend.common.editor.lineEditor;
import isocmd.backend.infra.cancellation;
import isocmd.backend.search.images.cache;
import isocmd.backend.database.core;
import isocmd.frontend.tui.input.history;
import isocmd.frontend.common.terminal.control;
import isocmd.frontend.common.editor.bindings.hotkeys;
import isocmd.frontend.common.editor.bindings.completion;
import isocmd.frontend.tui.selection.select;
import isocmd.backend.search.images.discovery;
import isocmd.backend.search.reporting;
import isocmd.frontend.common.prompts.resize;
import isocmd.frontend.common.terminal.syncOutput;
import isocmd.frontend.common.terminal.size;
import isocmd.backend.display.themes;
import isocmd.backend.ops.shared.results;
import isocmd.frontend.common.output.verbose;
import isocmd.backend.text.manipulation;
import isocmd.backend.database.refresh;
import isocmd.backend.platform.posix;
import isocmd.backend.search.isoTraversal;
import isocmd.backend.threadpool.threadpool;
import isocmd.backend.threadpool.workerGroup;
import isocmd.frontend.common.prompts.pause;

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
	if (end == 0 || header[end - 1] != '\n') {
		std::cout << "\n";
	}

	std::cout << UI::Palette::BoldReset << typedLine << resetColor << "\n";
}

namespace {
	using Paths = std::vector<std::string>;
	using Names = std::unordered_set<std::string>;

	/** @brief Retain prompt text and colors across search repaints. */
	struct SearchPrompt {
		const VerboseAndDatabaseTheme& theme;
		std::string header, typed;

		/**
		 * @brief Read a folder query, retaining the original line for resize repaints.
		 */
		EditorLine read(const std::string& prompt) {
			loadHistory(HistoryKind::FolderPath);
			restoreLineEditorBuffer();
			header = promptHeaderForRepaint(prompt);
			auto line = editLineWithResize(prompt, [&] {
				SyncOutput sync;
				clearScrollBuffer();
				std::cout << header << "\n";
				repaintCompletionListing();
				std::cout << "\033[A";
			});
			if (!line) {
				return std::nullopt;
			}
			typed = std::move(*line);
			armPendingInputRestore();
			editorStartupHook = nullptr;
			auto input = trimWhitespace(typed);
			if (input == "\x1b") {
				return std::nullopt;
			}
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

	/** @brief Suspend terminal input for the duration of a traversal. */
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

	/** @brief Keep roots, counters and synchronized diagnostics alive until all traversal jobs finish. */
	struct Scan {
		Paths roots;
		Names invalid, errors;
		std::atomic<std::size_t> total{0};
		std::mutex errorMutex;
		std::string history;

		/**
		 * @brief Split the folder query and collect valid roots, rejected paths and history text.
		 */
		void parse(const std::string& input, bool iso) {
			Names seen;
			std::string_view remaining(input), token;
			while (nextSemicolonPath(remaining, token)) {
				std::string path(token);
				if (iso) {
					path = trimWhitespace(path);
				}
				if (path.empty() || (!iso && !seen.insert(path).second)) {
					continue;
				}
				if (!isValidDirectory(path)) {
					invalid.insert(path);
					continue;
				}
				if (iso) {
					auto normalized = normalizeIsoSearchPath(path);
					if (!normalized) {
						invalid.insert(path);
						continue;
					}
					if (seen.insert(*normalized).second) {
						roots.push_back(std::move(*normalized));
					}
				} else {
					roots.push_back(path);
				}
				if (!history.empty()) {
					history += ';';
				}
				history += path;
			}
		}

		/**
		 * @brief Normalize and sort ISO roots, then suppress redundant descendants.
		 */
		void prepareIsoRoots(const std::string& input) {
			parse(input, true);
			if (!history.empty()) {
				editorAddHistory(history);
			}
			sortStringsLexically(roots);
			Paths filtered;
			for (auto& root : roots) {
				if (filtered.empty() || !root.starts_with(filtered.back() + "/")) {
					filtered.push_back(std::move(root));
				}
			}
			roots.swap(filtered);
		}

		/**
		 * @brief Build synchronized traversal error and cancellation callbacks for this scan.
		 */
		SearchCallbacks callbacks(const VerboseAndDatabaseTheme& dt, const std::string& label = {}) {
			std::string prefix, message;
			if (label.empty()) {
				appendText(prefix, {"\n", dt.red, "Error: "});
				appendText(message, {"\n", dt.yellow, "ISO search interrupted by user", dt.reset});
			} else {
				appendText(prefix, {dt.red, "Error traversing path: "});
				appendText(message, {dt.yellow, label, " search interrupted by user\n\n", dt.reset});
			}
			return {
				.error =
					[this, prefix = std::move(prefix),
						reset = dt.reset](std::string_view path, std::string_view detail) {
						std::lock_guard lock(errorMutex);
						std::string message;
						appendText(message, {prefix, path, " - ", detail, reset});
						errors.insert(std::move(message));
					},
				.cancelled =
					[this, message = std::move(message)] {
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
			const auto scanCallbacks = callbacks(prompt.theme);
			WorkerGroup<void> jobs(pool, roots.size());
			for (const auto& path : roots) {
				jobs.submit(
					[&, path] { discoverIsoFiles(path, files, total, results, -1, true, scanCallbacks); });
			}
		}
	};

	/**
	 * @brief Scan the submitted folders and report changes to the ISO database.
	 */
	void importFolders(const std::string& input, const SearchPrompt& prompt, bool& found) {
		Scan scan;
		Paths files;
		std::int64_t start;
		{
			InputBlock block;
			start = monotonicNowNs();
			scan.prepareIsoRoots(input);
			if (!scan.roots.empty()) {
				GlobalState::g_operationCancelled.store(false);
				runSearchWithProgress([&] { scan.discover(files, prompt); }, scan.total, prompt);
			}
		}
		resetLineEditorPagination();
		if (scan.roots.empty()) {
			if (scan.invalid.empty()) {
				return;
			}
			GlobalState::g_operationCancelled.store(false);
		} else {
			std::cout << "\n";
			saveHistory(HistoryKind::FolderPath);
		}
		DatabaseRefreshResult result{files, scan.roots, scan.invalid, scan.errors, scan.total, found, start};
		std::signal(posix::kSIGINT, posix::ignoreSignal());
		disable_ctrl_d();
		const auto theme = getVerboseTheme();
		displayDatabaseRefreshReport(finalizeDatabaseRefresh(result), theme, prompt);
	}
} // namespace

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
		try {
			const auto dt = getDatabaseTheme();
			SearchPrompt prompt{dt, {}, {}};
			auto input = prompt.read(constructDatabasePrompt(dt));
			if (!input) {
				return;
			}
			if (!dispatchIsoSearchCommand(*input, prompt)) {
				importFolders(*input, prompt, found);
			}
		} catch (const std::exception& e) {
			const auto dt = getDatabaseTheme();
			pressEnterToContinueWithRepaint([&] {
				SyncOutput sync;
				std::cerr << "\n"
				          << dt.red << "Unable to access ISO database: " << e.what() << dt.reset << std::endl;
			});
		}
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
	const auto kind = ImageCacheStore::kindFor(fileType);
	if (!kind) {
		return;
	}
	const std::string formatLabel(info->label);

	std::vector<std::string> files;
	files.reserve(1000);

	for (;;) {
		SyncOutput frame;
		prepareSearch();
		SearchLineEditorGuard guard;
		SearchPrompt prompt{dt, {}, {}};
		auto input = prompt.read(buildSearchPrompt(dt, fileExtension));
		if (!input) {
			return;
		}
		if (input->find_first_not_of(" \t\n\r") == std::string::npos) {
			continue;
		}
		bool list = false;
		if (dispatchImageSearchCommand(*input, *kind, formatLabel, fileExtension, files, fileType, list,
				state, prompt)) {
			continue;
		}

		Scan scan;
		scan.parse(*input, false);
		const auto start = monotonicNowNs();
		Names discovered;
		int previous = 0;
		const auto callbacks = scan.callbacks(dt, formatLabel);
		setupSignalHandlerCancellations();
		GlobalState::g_operationCancelled.store(false);
		{
			InputBlock block;
			auto discover = [&] {
				files = discoverAndCacheImageFiles(scan.roots, discovered, previous, *kind, callbacks,
					scan.total);
			};
			if (scan.roots.empty()) {
				discover();
			} else {
				runSearchWithProgress(discover, scan.total, prompt);
			}
			std::cout << '\n';
		}
		if (!scan.roots.empty()) {
			try {
				editorAddHistory(scan.history);
				saveHistory(HistoryKind::FolderPath);
			} catch (const std::exception& e) {
				std::cerr << "\n\n"
				          << dt.red << "Unable to access local database: " << e.what() << dt.reset
				          << std::endl;
			}
		}
		const bool found = !discovered.empty();
		ImageSearchReportContext report{fileExtension, discovered, scan.invalid, scan.errors,
			scan.roots,    files,      found,        list,
			previous,      scan.total, start};
		verboseImageSearchResults(report, prompt);
		if (found && !files.empty() && !GlobalState::g_operationCancelled.load()) {
			selectForImageFiles(fileType, files, list, state);
		}
	}
}
