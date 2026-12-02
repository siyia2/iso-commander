// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.platform.posix;
import isocmd.input.lineEditor.lineEditor;
import isocmd.core.cancellation;
import isocmd.core.imageCacheStore;
import isocmd.core.paths;
import isocmd.database.databaseOps;
import isocmd.input.history;
import isocmd.input.terminalControl;
import isocmd.input.lineEditor.promptCompletion;
import isocmd.search.ui.search;
import isocmd.search.backend.imageSearchBackend;
import isocmd.threadpool.threadpool;
import isocmd.ui.interface.pausePrompts;
import isocmd.ui.display.lineEditorResize;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.cli.termSize;
import isocmd.ui.display.themes;
import isocmd.ui.info.verbose;
import isocmd.util.stringManipulation;

namespace fs = std::filesystem;

/**
 * @brief Scanning and RAM caching for disc-image files.
 *
 * Handles BIN/IMG/MDF/NRG/DAA/GBI/UIF/B5I/BWI/CDI/PDI RAM caches and drives the interactive
 * file-selection UIs. ISO scanning and database import live in the companion
 * ISO source file.
 */

/**
 * @brief Selects the cache vector for the active disc-image format mode.
 *
 * @param store RAM cache snapshot containing every format's cache.
 * @param mode  Format selection flags; checked in priority order
 *              DAA/GBI → UIF → B5I/BWI → CDI → PDI → MDF → NRG → BIN/IMG.
 * @return Const reference to the selected cache vector.
 */
static const std::vector<std::string>& selectCache(const RamCacheStore& store, CacheMode mode) {

	if (mode.daa) return store.daaGbi;
	if (mode.uif) return store.uif;
	if (mode.b5i) return store.b5i;
	if (mode.cdi) return store.cdi;
	if (mode.pdi) return store.pdi;
	if (mode.mdf) return store.mdfMds;
	if (mode.nrg) return store.nrg;
	return store.binImg;

}

/**
 * @brief Copies the selected disc-image cache for listing.
 *
 * Selects the cache according to the active format mode. When @p list is true,
 * copies its contents into @p files; if the selected cache is empty, displays
 * a message, waits for input, and clears @p files.
 *
 * If the cache is empty, the message screen is repainted through
 * @p repaintHeader on a terminal resize, so the prompt header and the line
 * the user typed stay visible above the message.
 *
 * @param files         Receives the selected cache contents.
 * @param list          Enables listing and its user interaction.
 * @param fileExtension Format label used in the empty-cache message.
 * @param store         RAM cache snapshot containing every format's cache.
 * @param mode          Format selection flags used to pick the active cache.
 * @param repaintHeader Optional callback that prints the prompt header and
 *                      typed line; invoked only on resize repaints, not on
 *                      the first draw.
 */
static void ramCacheList(std::vector<std::string>& files,
                         bool list,
                         const std::string& fileExtension,
                         const RamCacheStore& store,
                         CacheMode mode,
                         const std::function<void()>& repaintHeader) {

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	const VerboseAndDatabaseTheme dt = getDatabaseTheme();
	const auto& activeCache = selectCache(store, mode);

	if (!list) {
		return;
	}

	if (activeCache.empty()) {
		bool firstDraw = true;

		auto render = [&] {

			SyncOutput sync;

			if (!firstDraw && repaintHeader) repaintHeader();
			firstDraw = false;

			std::cout << "\n" << dt.yellow << "No cached " << fileExtension
			          << " entries to display.\033[J"
			          << dt.reset << "\n";

		};
		pressEnterToContinueWithRepaint(render);

		files.clear();
		clearScrollBuffer();
		return;
	}

	files = activeCache;

}

/**
 * @brief Selects a mutable cache and its display label in cache-list priority order.
 * @param mode Active format flags (BIN/IMG is the fallback).
 * @return Label and reference to the selected global cache.
 */
static std::pair<std::string_view, std::vector<std::string>&> selectMutableCache(CacheMode mode) {

	if (mode.daa) return {"DAA/GBI", imageCaches.entry(ImageCacheStore::Kind::daaGbi).files};
	if (mode.uif) return {"UIF", imageCaches.entry(ImageCacheStore::Kind::uif).files};
	if (mode.b5i) return {"B5I/BWI", imageCaches.entry(ImageCacheStore::Kind::b5i).files};
	if (mode.cdi) return {"CDI", imageCaches.entry(ImageCacheStore::Kind::cdi).files};
	if (mode.pdi) return {"PDI", imageCaches.entry(ImageCacheStore::Kind::pdi).files};
	if (mode.mdf) return {"MDF", imageCaches.entry(ImageCacheStore::Kind::mdfMds).files};
	if (mode.nrg) return {"NRG", imageCaches.entry(ImageCacheStore::Kind::nrg).files};
	return {"BIN/IMG", imageCaches.entry(ImageCacheStore::Kind::binImg).files};

}

/**
 * @brief Clears the selected disc-image cache and displays the result.
 * @param mode Active format flags.
 * @param repaintHeader Optional callback that redraws the caller's prompt.
 */
static void clearRamCache(CacheMode mode, const std::function<void()>& repaintHeader) {

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	const VerboseAndDatabaseTheme dt = getDatabaseTheme();
	const auto [cacheType, cache] = selectMutableCache(mode);
	const bool cacheIsEmpty = cache.empty();
	if (!cacheIsEmpty) std::vector<std::string>().swap(cache);

	bool firstDraw = true;

	auto render = [&, cacheType, cacheIsEmpty] {

		SyncOutput sync;

		if (!firstDraw && repaintHeader) repaintHeader();
		firstDraw = false;

		if (cacheIsEmpty) {
			std::cout << "\n" << dt.yellow << cacheType
			          << " cache is empty. Nothing to clear.\033[J"
			          << dt.reset << "\n";
		} else {
			std::cout << "\n" << dt.green << cacheType
			          << " cache cleared.\033[J"
			          << dt.reset << "\n";
		}

	};

	pressEnterToContinueWithRepaint(render);

	clearScrollBuffer();

}

void selectForImageFiles(const std::string& fileType, std::vector<std::string>& files, bool& list, std::shared_ptr<RefreshState> state);

/**
 * @brief Handles special commands in the disc-image search interface.
 *
 * Dispatches database statistics, history clearing, help, cache clearing, and
 * cache listing commands. Listing may proceed to the interactive file
 * selection interface.
 *
 * @param input         Raw user input to test against the special-command set.
 * @param mode          Format selection flags forwarded to cache-clearing/list.
 * @param fileExtension Format label used for listing and messages.
 * @param files         Receives cached files when @c ls is handled.
 * @param fileType      Format category forwarded to file selection.
 * @param list          Set to true when the @c ls command is handled.
 * @param state         Shared refresh state forwarded to file selection.
 * @param repaintHeader Optional callback that repaints the caller's prompt on
 *                      resize.
 * @return true if @p input was handled, false otherwise.
 */
static bool dispatchImageSearchCommand(const std::string& input,
                                                        CacheMode mode,
                                                        const std::string& fileExtension,
                                                        std::vector<std::string>& files,
                                                        const std::string& fileType,
                                                        bool& list,
                                                        std::shared_ptr<RefreshState> state,
                                                        const std::function<void()>& repaintHeader) {

	if (input == "*stats") {
		displayDatabaseStatistics(GlobalState::databaseFilePath, GlobalState::maxDatabaseSize);
		return true;
	}
	if (input == "!clr_paths" || input == "!clr_filter") {
		clearHistory(input, repaintHeader);
		return true;
	}
	if (input == "?") {
		bool isCpMv = false, import2ISO = false;
		helpSearches(isCpMv, import2ISO, false);
		return true;
	}
	if (input == "!clr") {
		clearRamCache(mode, repaintHeader);
		return true;
	}
	if (input == "ls") {
		list = true;
		const RamCacheStore store{
			imageCaches.entry(ImageCacheStore::Kind::binImg).files,
			imageCaches.entry(ImageCacheStore::Kind::mdfMds).files,
			imageCaches.entry(ImageCacheStore::Kind::nrg).files,
			imageCaches.entry(ImageCacheStore::Kind::uif).files,
			imageCaches.entry(ImageCacheStore::Kind::b5i).files,
			imageCaches.entry(ImageCacheStore::Kind::cdi).files,
			imageCaches.entry(ImageCacheStore::Kind::pdi).files,
			imageCaches.entry(ImageCacheStore::Kind::daaGbi).files,
		};

		ramCacheList(files, list, fileExtension, store, mode, repaintHeader);
		if (!files.empty()) {
			selectForImageFiles(fileType, files, list, state);
		}
		return true;
	}
	return false;

}

/// Configuration structure representing a disc-image file type and its extension.
struct FileTypeConfig {
	std::string extension;
	std::string name;
};

/**
 * @brief Retrieves the static configuration map for supported disc-image file types.
 *
 * @return const std::unordered_map<std::string, FileTypeConfig>& Reference to the file type map.
 */
static const std::unordered_map<std::string, FileTypeConfig>& getFileTypeMap() {

	static const std::unordered_map<std::string, FileTypeConfig> fileTypeMap = {
		{"bin", {".bin/.img", "BIN/IMG"}},
		{"mdf", {".mdf",      "MDF"    }},
		{"nrg", {".nrg",      "NRG"    }},
		{"daa", {".daa/.gbi", "DAA/GBI"}},
		{"uif", {".uif", "UIF"}},
		{"b5i", {".b5i/.bwi", "B5I/BWI"}},
		{"cdi", {".cdi", "CDI"}},
		{"pdi", {".pdi", "PDI"}}
	};
	return fileTypeMap;

}

/**
 * @brief Constructs the colored terminal input prompt for directory selection.
 *
 * @param dt            The active verbose and database theme styling colors.
 * @param fileExtension The target file extension/category string (e.g., ".bin/.img").
 * @return std::string  The formatted and ANSI-coded line editor prompt string.
 */
static std::string buildSearchPrompt(const VerboseAndDatabaseTheme& dt, const std::string& fileExtension) {

	std::string prompt("\001");
	prompt
	    .append(dt.green)
	    .append("\002FolderPaths\001")
	    .append(dt.blue)
	    .append("\002 ↵ to search for \001")
	    .append(dt.orange)
	    .append("\002")
	    .append(fileExtension)
	    .append("\001")
	    .append(dt.blue)
	    .append("\002 entries and cache in \001")
	    .append(dt.yellow)
	    .append("\002RAM\001")
	    .append(dt.blue)
	    .append("\002, ? for help:\n\001")
	    .append(dt.reset)
	    .append("\002");
	return prompt;

}

/**
 * @brief Reprints the prompt header and the user's previously typed line during screen repaints or terminal resizes.
 *
 * Strips out trailing ANSI codes and marker characters cleanly to ensure output starts on a fresh line.
 *
 * @param header     The formatted prompt header string.
 * @param typedLine  The exact string currently typed into the line editor buffer by the user.
 * @param resetColor The theme color reset code.
 */
static void printRepaintedCallerPrompt(const std::string& header, const std::string& typedLine, const std::string& resetColor) {

	std::cout << header;

	// Make sure the typed line starts on a new line: find the last
	// visible character of the header, skipping trailing ANSI SGR
	// sequences (e.g. "\033[0m") and line editor's \001/\002 markers.
	std::size_t end = header.size();
	while (end > 0) {
		const char c = header[end - 1];
		if (c == '\001' || c == '\002') { --end; continue; }
		if (c == 'm') {
			const std::size_t esc = header.rfind('\033', end - 1);
			if (esc != std::string::npos && esc + 1 < end && header[esc + 1] == '[') {
				end = esc;
				continue;
			}
		}
		break;
	}
	if (end == 0 || header[end - 1] != '\n') std::cout << "\n";

	std::cout << UI::Palette::BoldReset << typedLine << resetColor << "\n";

}

/**
 * @brief Initializes signal handlers, completion hooks, keybindings, and history for each search iteration.
 *
 * Enables Ctrl+D handling, installs the completion and keybinding hooks,
 * clears the cancellation flag, clears the scroll buffer, and reloads
 * line editor history.
 */
static void initializeIterationState() {

	enable_ctrl_d();
	setupSignalHandlerCancellations();
	editorCompletionHook = my_special_completion_entry;
	setup_custom_keybindingsForSearches();
	GlobalState::g_operationCancelled.store(false);
	clearScrollBuffer();
	bool filterHistory = false;
	loadHistory(filterHistory);
	RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = 1;

}

/**
 * @brief Tokenizes, deduplicates, and validates semicolon-delimited directory search paths.
 *
 * @param inputSearch           The raw semicolon-separated input string entered by the user.
 * @param directoryPaths        Output vector populated with valid validated directory paths.
 * @param invalidDirectoryPaths Output set containing paths that failed validation.
 * @param cleanedInput          Output string containing only valid semicolon-joined paths for history insertion.
 */
static void parseAndValidateDirectories(
    const std::string& inputSearch,
    std::vector<std::string>& directoryPaths,
    std::unordered_set<std::string>& invalidDirectoryPaths,
    std::string& cleanedInput
) {

	std::istringstream ss(inputSearch);
	std::string path;
	std::unordered_set<std::string> uniquePaths;
	while (std::getline(ss, path, ';')) {
		if (!path.empty() && uniquePaths.insert(path).second) {
			if (isValidDirectory(path)) {
				directoryPaths.push_back(path);
				if (!cleanedInput.empty()) cleanedInput += ';';
				cleanedInput += path;
			} else {
				invalidDirectoryPaths.insert(path);
			}
		}
	}

}

/**
 * @brief Runs the interactive search and caching workflow for disc-image files.
 *
 * Prompts for semicolon-delimited directory paths, skips empty and exact
 * duplicate tokens, validates the remaining tokens, scans valid directories
 * in parallel, updates the selected RAM cache, and displays the results.
 * Tokens are not trimmed before validation. Special commands provide help,
 * statistics, history clearing, cache clearing, and cached-file listing.
 *
 * Only valid directory tokens are added to line editor history, preserving
 * their entered text and order. If new files are found and the scan was not
 * cancelled, the user is taken to the file-selection interface.
 *
 * @param fileTypeChoice Format category: "bin", "img", "mdf", "nrg", "daa", "gbi", "uif", "b5i", "cdi", "pdi".
 * @param state          Shared refresh state forwarded to file selection.
 */
void promptImageSearch(const std::string& fileTypeChoice, std::shared_ptr<RefreshState> state) {

	PendingLineEditorTextClearGuard pendingTextGuard;

	const auto& fileTypeMap = getFileTypeMap();
	const auto configIt = fileTypeMap.find(fileTypeChoice);
	const VerboseAndDatabaseTheme dt = getDatabaseTheme();

	if (configIt == fileTypeMap.end()) {
		std::cout << dt.red << "Invalid file type choice. Supported types: BIN/IMG, MDF, NRG, DAA/GBI, UIF, B5I/BWI, CDI, PDI" << dt.reset << "\n";
		return;
	}

	const std::string& fileType      = fileTypeChoice;
	const std::string& fileExtension = configIt->second.extension;
	const bool modeMdf = (fileType == "mdf");
	const bool modeNrg = (fileType == "nrg");
	const bool modeDaa = (fileType == "daa");
	const bool modeUif = (fileType == "uif");
	const bool modeB5i = (fileType == "b5i");
	const bool modeCdi = (fileType == "cdi");
	const bool modePdi = (fileType == "pdi");

	std::vector<std::string> files;
	files.reserve(1000);

	while (true) {
		int currentCacheOld = 0;
		std::vector<std::string> directoryPaths;
		std::unordered_set<std::string> invalidDirectoryPaths, processedErrorsFind;
		std::atomic<std::size_t> totalFiles{0};
		std::string cleanedInput;
		bool filterHistory = false;

		SyncOutput promptFrame;
		initializeIterationState();
		SearchLineEditorGuard guard;
		RestoreLineEditorBuffer();

		const std::string prompt = buildSearchPrompt(dt, fileExtension);

		const auto repaintPrompt = [&] {

			SyncOutput sync;
			clearScrollBuffer();
			std::cout << promptHeaderForRepaint(prompt) << "\n";
			repaintCompletionListing();
			std::cout << "\033[A";

		};

		std::string typedLine;
		const auto repaintCallerPrompt = [&] {

			printRepaintedCallerPrompt(promptHeaderForRepaint(prompt), typedLine, dt.reset);

		};

		EditorLine searchQuery = editLineWithResize(prompt, repaintPrompt);
		if (!searchQuery) return;

		typedLine = *searchQuery;

		armPendingInputRestore();
		editorStartupHook = nullptr;

		const std::string inputSearch = trimWhitespace(*searchQuery);
		if (inputSearch == "\x1b") return;
		if (inputSearch.find_first_not_of(" \t\n\r") == std::string::npos) continue;

		bool list = false;
		if (dispatchImageSearchCommand(
		        inputSearch,
		        CacheMode{modeMdf, modeNrg, modeDaa, modeUif, modeB5i, modeCdi, modePdi},
		        fileExtension,
		        files,
		        fileType,
		        list,
		        state,
		        repaintCallerPrompt))
		    continue;

		std::cout << " \n\033[3H\033[J\n";

		parseAndValidateDirectories(inputSearch, directoryPaths, invalidDirectoryPaths, cleanedInput);

		bool newFilesFound = false;
		const auto start_time = monotonicNowNs();

		std::unordered_set<std::string> fileNames;
		files = findFiles(directoryPaths, fileNames, currentCacheOld, fileType,
		                  [&](const std::string&, const std::string&) { newFilesFound = true; },
		                  processedErrorsFind, totalFiles);

		try {
			if (!directoryPaths.empty()) {
				editorAddHistory(cleanedInput);
				saveHistory(filterHistory);
			}
		} catch (const std::exception& e) {
			std::cerr << "\n\n" << dt.red << "Unable to access local database: " << e.what()
			          << dt.reset << std::endl;
		}

		ImageSearchRequest req{
			.fileExtension         = fileExtension,
			.fileNames             = fileNames,
			.invalidDirectoryPaths = invalidDirectoryPaths,
			.processedErrorsFind   = processedErrorsFind,
			.directoryPaths        = directoryPaths,
			.files                 = files,
			.newFilesFound         = newFilesFound,
			.list                  = list,
			.currentCacheOld       = currentCacheOld,
			.totalFiles            = totalFiles,
			.start_time_ns         = start_time,
		};
		verboseImageSearchResults(req, repaintCallerPrompt);

		if (!newFilesFound) continue;

		if (!files.empty() && !GlobalState::g_operationCancelled.load())
		    selectForImageFiles(fileType, files, list, state);
	}

}
