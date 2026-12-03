// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.platform.posix;
import isocmd.core.lists;
import isocmd.core.paths;
import isocmd.database.databaseOps;
import isocmd.search.ui.search;
import isocmd.core.caches;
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
 * @brief Displays database statistics including on-disk and RAM usage.
 *
 * Ignores SIGINT, disables Ctrl-D handling, and creates the ISO database,
 * history, and filter-history files if absent. Then prints capacity, entry
 * counts, and locations for the ISO and history databases, followed by
 * RAM-buffered entry counts for the various caches.
 *
 * @param databaseFilePath Path to the ISO database file.
 * @param maxDatabaseSize Maximum allowed database size, in bytes.
 */
void displayDatabaseStatistics(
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

/**
 * @brief Handles database management commands.
 *
 * Dispatches database statistics, database clearing, and history-clearing
 * commands based on inputSearch.
 *
 * @param inputSearch Command string to process.
 * @param repaintHeader Callback invoked to repaint the screen header when needed.
 */
void dispatchDatabaseCommands(
    const std::string& inputSearch,
    const std::function<void()>& repaintHeader
) {

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	auto db = resolveDatabaseTheme();

	if (inputSearch == "*stats") {
		displayDatabaseStatistics(
		    GlobalState::databaseFilePath,
		    GlobalState::maxDatabaseSize
		);
	} else if (inputSearch == "!clr") {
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
	} else if (
	    inputSearch == "!clr_paths" ||
	    inputSearch == "!clr_filter"
	) {
		clearHistory(inputSearch, repaintHeader);
	}


}
