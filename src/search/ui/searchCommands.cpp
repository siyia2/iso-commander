// SPDX-License-Identifier: GPL-3.0-or-later

module isocmd.search.ui.search;

import std;
import isocmd.ui.info.help;
import isocmd.platform.posix;
import isocmd.core.isoList;
import isocmd.core.paths;
import isocmd.database.databaseOps;
import isocmd.select.selectEntry;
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
 * Ignores SIGINT, disables Ctrl-D handling, and creates missing
 * database and history files. Displays capacity, entry counts,
 * file locations, and cached entry statistics with consistent
 * section formatting and converter menu ordering.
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

        auto printHeading = [&](std::string_view heading) {
            std::cout << "\n" << accent << "=== "
                      << heading << " ==="
                      << reset << "\n\n";
        };

        auto printLabel = [&](std::string_view name, int width) {
            std::cout << label
                      << std::left << std::setw(width) << name
                      << std::right << data;
        };

        auto printCache = [&](std::string_view name,
                              std::string_view color,
                              std::size_t count,
                              int width = 7) {
            std::cout << color
                      << std::left << std::setw(width) << name
                      << std::right << " : "
                      << data << count << reset << "\n";
        };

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

            // ISO database
            printHeading("ISO Database");

            const auto fileSizeInBytes =
                std::filesystem::file_size(databaseFilePath);

            const double fileSizeInKB =
                fileSizeInBytes / 1024.0;

            const double maxDatabaseSizeInKB =
                maxDatabaseSize / 1024.0;

            const double usagePercentage =
                (fileSizeInBytes * 100.0) / maxDatabaseSize;

            constexpr int isoLabelWidth = 10;

            printLabel("Capacity:", isoLabelWidth);
            std::cout << std::fixed << std::setprecision(0)
                      << fileSizeInKB << "KB/"
                      << maxDatabaseSizeInKB << "KB ("
                      << std::setprecision(1)
                      << usagePercentage << "%)"
                      << reset << "\n";

            printLabel("Entries:", isoLabelWidth);
            std::cout << countNonEmptyLines(databaseFilePath)
                      << reset << "\n";

            printLabel("Location:", isoLabelWidth);
            std::cout << "'" << databaseFilePath << "'"
                      << reset << "\n";

            // History database
            printHeading("History Database");

            std::cout
                << label << "FolderPath Entries: "
                << data << countNonEmptyLines(GlobalState::historyFilePath)
                << "/" << GlobalState::MAX_HISTORY_LINES
                << reset << "\n"
                << label << "Location: "
                << data << "'" << GlobalState::historyFilePath << "'"
                << reset << "\n\n";

            std::cout
                << label << "FilterTerm Entries: "
                << data << countNonEmptyLines(GlobalState::filterHistoryFilePath)
                << "/" << GlobalState::MAX_HISTORY_PATTERN_LINES
                << reset << "\n"
                << label << "Location: "
                << data << "'" << GlobalState::filterHistoryFilePath << "'"
                << reset << "\n";

            // Cached entries
            printHeading("Cached Entries");

            printCache(
                "STR", str,
                GlobalCaches::transformationCache.size() +
                GlobalCaches::cachedParsesForUmount.size(),
                3
            );

            std::cout << "\n";

            printCache(
                "ISO", label,
                GlobalState::globalIsoFileList.size(),
                3
            );

            std::cout << "\n";

            using Kind = ImageCacheStore::Kind;

            // Matches the Convert2ISO menu ordering.
            constexpr std::pair<std::string_view, Kind> caches[] = {
                {"BIN/IMG", Kind::binImg},
                {"DAA/GBI", Kind::daaGbi},
                {"MDF",     Kind::mdfMds},
                {"NRG",     Kind::nrg},
                {"UIF",     Kind::uif},
                {"B5I/BWI", Kind::b5i},
                {"CDI",     Kind::cdi},
                {"PDI",     Kind::pdi}
            };

            for (const auto& [name, kind] : caches) {
                printCache(
                    name, path,
                    imageCaches.entry(kind).files.size()
                );
            }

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
static bool dispatchSharedSearchCommand(const std::string& input, bool ImportISO,
                                        const std::function<void()>& repaintHeader) {
	if (input == "?") {
		helpSearches(false, ImportISO, false);
		return true;
	}
	if (input == "*stats") {
		// Preserve the ISO dispatcher's additional terminal setup.
		if (ImportISO) {
			prepareIsoDatabaseCommand();
		}
		displayStatistics(GlobalState::databaseFilePath, GlobalState::maxDatabaseSize);
		return true;
	}
	if (input == "!clr_paths" || input == "!clr_filter") {
		if (ImportISO) {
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
