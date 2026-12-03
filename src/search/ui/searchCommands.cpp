// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.platform.posix;
import isocmd.core.isoList;
import isocmd.core.paths;
import isocmd.database.databaseOps;
import isocmd.search.ui.search;
import isocmd.select.select;
import isocmd.core.stringCaches;
import isocmd.core.imageCacheStore;
import isocmd.input.history;
import isocmd.input.terminalControl;
import isocmd.ui.interface.pausePrompts;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.display.themes;

/**
 * @brief Counts non-empty lines in a file.
 *
 * A line is considered non-empty if it contains at least one character other
 * than space, tab, newline, carriage return, form feed, or vertical tab.
 *
 * @param filePath Path to the file to analyze.
 * @return Number of non-empty lines, or -1 if the file cannot be opened.
 */
static int countNonEmptyLines(const std::string& filePath) {

	std::ifstream file(filePath);

	if (!file.is_open()) {
		std::cerr << "Unable to open file: " << filePath << std::endl;
		return -1;
	}

	int nonEmptyLineCount = 0;
	std::string line;

	while (std::getline(file, line)) {
		if (!line.empty() &&
		    line.find_first_not_of(" \t\n\r\f\v") != std::string::npos) {
			++nonEmptyLineCount;
		}
	}

	file.close();
	return nonEmptyLineCount;

}

/**
 * @brief Displays on-disk database and in-memory cache statistics.
 *
 * Ignores SIGINT, disables Ctrl-D handling, and creates the ISO database,
 * history, and filter-history files if absent. Then prints capacity, entry
 * counts, and locations for the ISO and history databases, followed by
 * RAM-buffered entry counts for the various caches.
 *
 * @param databaseFilePath Path to the ISO database file.
 * @param maxDatabaseSize Maximum allowed database size, in bytes.
 */
static void displayStatistics(
    const std::string& databaseFilePath,
    std::uintmax_t maxDatabaseSize
) {

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	auto render = [&] {

		SyncOutput sync;
		clearScrollBuffer();

		auto [label, accent, warning, error, reset, path,
		      highlight, data, str] = resolveDatabaseTheme();

		(void)highlight;

		try {
			for (const auto& filePath : {
					databaseFilePath,
					GlobalState::historyFilePath,
					GlobalState::filterHistoryFilePath
				}) {
				if (!std::filesystem::exists(filePath)) {
					std::ofstream createFile(filePath);
				}
			}

			std::cout << "\n" << accent << "=== ISO Database ==="
			          << reset << "\n";

			std::uintmax_t fileSizeInBytes =
			    std::filesystem::file_size(databaseFilePath);

			double fileSizeInKB = fileSizeInBytes / 1024.0;
			double maxDatabaseSizeInKB = maxDatabaseSize / 1024.0;
			double usagePercentage =
			    (fileSizeInBytes * 100.0) / maxDatabaseSize;

			std::cout
			    << "\n" << label << "Capacity: "
			    << data << std::fixed << std::setprecision(0)
			    << fileSizeInKB << "KB/" << maxDatabaseSizeInKB
			    << "KB (" << std::setprecision(1)
			    << usagePercentage << "%)"
			    << "\n" << label << "Entries:  "
			    << data << countNonEmptyLines(databaseFilePath)
			    << "\n" << label << "Location: "
			    << data << "'" << databaseFilePath << "'"
			    << reset << "\n";

			std::cout
			    << "\n" << accent << "=== History Database ==="
			    << reset << "\n"
			    << "\n" << label << "FolderPath Entries: "
			    << data << countNonEmptyLines(GlobalState::historyFilePath)
			    << "/" << GlobalState::MAX_HISTORY_LINES
			    << "\n" << label << "Location: "
			    << data << "'" << GlobalState::historyFilePath << "'"
			    << "\n\n" << label << "FilterTerm Entries: "
			    << data << countNonEmptyLines(GlobalState::filterHistoryFilePath)
			    << "/" << GlobalState::MAX_HISTORY_PATTERN_LINES
			    << "\n" << label << "Location: "
			    << data << "'" << GlobalState::filterHistoryFilePath << "'"
			    << std::endl;

			std::cout << "\n" << accent << "=== Buffered Entries ==="
			          << reset << "\n";

			std::cout
			    << str << "\nSTR → RAM: " << data
			    << (GlobalCaches::transformationCache.size() +
			        GlobalCaches::cachedParsesForUmount.size())
			    << "\n";

			std::cout
			    << "\n" << label << "ISO → RAM: "
			    << data << GlobalState::globalIsoFileList.size() << "\n";

			std::cout
			    << "\n" << path << "BIN/IMG → RAM: "
			    << data << imageCaches.entry(ImageCacheStore::Kind::binImg).files.size() << "\n"
			    << path << "DAA/GBI → RAM: "
			    << data << imageCaches.entry(ImageCacheStore::Kind::daaGbi).files.size() << "\n"
				<< path << "B5I/BWI → RAM: " << data << imageCaches.entry(ImageCacheStore::Kind::b5i).files.size() << "\n"
			    << path << "MDF → RAM: "
			    << data << imageCaches.entry(ImageCacheStore::Kind::mdfMds).files.size() << "\n"
			    << path << "NRG → RAM: "
			    << data << imageCaches.entry(ImageCacheStore::Kind::nrg).files.size() << "\n"
			    << path << "UIF → RAM: "
			    << data << imageCaches.entry(ImageCacheStore::Kind::uif).files.size() << "\n"
			    << path << "CDI → RAM: " << data << imageCaches.entry(ImageCacheStore::Kind::cdi).files.size() << "\n"
			    << path << "PDI → RAM: " << data << imageCaches.entry(ImageCacheStore::Kind::pdi).files.size() << "\n";

		} catch (const std::filesystem::filesystem_error& e) {
			std::cerr
			    << "\n" << error
			    << "Error: Unable to access database file: "
			    << warning << "'" << e.path1().string() << "'"
			    << error << ".\n" << reset;
		}

	};

	pressEnterToReturnWithRepaint(render);

}

/** @brief Prepares the terminal for an ISO database maintenance command. */
static void prepareIsoDatabaseCommand() {
	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();
}

/** @brief Handles commands common to both interactive search interfaces. */
static bool dispatchSharedSearchCommand(const std::string& input, bool import2ISO,
                                        const std::function<void()>& repaintHeader) {
	if (input == "?") {
		helpSearches(false, import2ISO, false);
		return true;
	}
	if (input == "*stats") {
		// Preserve the ISO dispatcher's additional terminal setup.
		if (import2ISO) {
			prepareIsoDatabaseCommand();
		}
		displayStatistics(GlobalState::databaseFilePath, GlobalState::maxDatabaseSize);
		return true;
	}
	if (input == "!clr_paths" || input == "!clr_filter") {
		if (import2ISO) {
			prepareIsoDatabaseCommand();
		}
		clearHistory(input, repaintHeader);
		return true;
	}
	return false;
}

/** @brief Clears the ISO database and displays the result. */
static void clearIsoDatabaseCommand(const std::function<void()>& repaintHeader) {
	prepareIsoDatabaseCommand();
	auto db = resolveDatabaseTheme();

	if (!clearIsoDatabase()) {
		auto render = [&] {

			SyncOutput sync;
			clearScrollBuffer();

			// Screen was just cleared, so the header is always needed here.
			if (repaintHeader) {
				repaintHeader();
			}

			std::cerr
			    << "\n" << db.error
			    << "Error clearing ISO database: "
			    << db.warning << "File missing or inaccessible"
			    << db.error << ".\033[J" << std::endl;

		};

		pressEnterToContinueWithRepaint(render);
	} else {
		bool firstDraw = true;

		auto render = [&] {

			SyncOutput sync;

			if (!firstDraw && repaintHeader) {
				repaintHeader();
			}

			firstDraw = false;

			std::cout
			    << "\n" << db.highlight
			    << "ISO database cleared successfully."
			    << "\033[J" << std::endl;

		};

		pressEnterToContinueWithRepaint(render);

		clearIsoDatabaseList();
	}
}

bool dispatchIsoSearchCommand(const std::string& input,
                              const std::function<void()>& repaintHeader) {
	if (dispatchSharedSearchCommand(input, true, repaintHeader)) {
		return true;
	}
	if (input == "!clr") {
		clearIsoDatabaseCommand(repaintHeader);
		return true;
	}
	return input.find_first_not_of(" \t\n\r") == std::string::npos;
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
 * @param kind          Active cache kind.
 * @param repaintHeader Optional callback that prints the prompt header and
 *                      typed line; invoked only on resize repaints, not on
 *                      the first draw.
 */
static void ramCacheList(std::vector<std::string>& files,
                         bool list,
                         const std::string& fileExtension,
                         ImageCacheStore::Kind kind,
                         const std::function<void()>& repaintHeader) {

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	const VerboseAndDatabaseTheme dt = getDatabaseTheme();
	const auto& activeCache = imageCaches.entry(kind).files;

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
 * @brief Clears the selected disc-image cache and displays the result.
 * @param kind Active cache kind.
 * @param cacheType Display label for the cache.
 * @param repaintHeader Optional callback that redraws the caller's prompt.
 */
static void clearRamCache(ImageCacheStore::Kind kind, std::string_view cacheType,
                          const std::function<void()>& repaintHeader) {

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	const VerboseAndDatabaseTheme dt = getDatabaseTheme();
	auto& cache = imageCaches.entry(kind).files;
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

/**
 * @brief Handles special commands in the disc-image search interface.
 *
 * Dispatches database statistics, history clearing, help, cache clearing, and
 * cache listing commands. Listing may proceed to the interactive file
 * selection interface.
 *
 * @param input         Raw user input to test against the special-command set.
 * @param kind          Active cache kind.
 * @param formatLabel   Display label for the format.
 * @param fileExtension Format label used for listing and messages.
 * @param files         Receives cached files when @c ls is handled.
 * @param fileType      Format category forwarded to file selection.
 * @param list          Set to true when the @c ls command is handled.
 * @param state         Shared refresh state forwarded to file selection.
 * @param repaintHeader Optional callback that repaints the caller's prompt on
 *                      resize.
 * @return true if @p input was handled, false otherwise.
 */
bool dispatchImageSearchCommand(const std::string& input,
                                                        ImageCacheStore::Kind kind,
                                                        std::string_view formatLabel,
                                                        const std::string& fileExtension,
                                                        std::vector<std::string>& files,
                                                        const std::string& fileType,
                                                        bool& list,
                                                        std::shared_ptr<RefreshState> state,
                                                        const std::function<void()>& repaintHeader) {

	if (dispatchSharedSearchCommand(input, false, repaintHeader)) {
		return true;
	}
	if (input == "!clr") {
		clearRamCache(kind, formatLabel, repaintHeader);
		return true;
	}
	if (input == "ls") {
		list = true;
		ramCacheList(files, list, fileExtension, kind, repaintHeader);
		if (!files.empty()) {
			selectForImageFiles(fileType, files, list, state);
		}
		return true;
	}
	return false;

}

