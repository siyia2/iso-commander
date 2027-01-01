// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file commands.cpp
 * @brief Database maintenance commands and search statistics.
 */

module isocmd.frontend.tui.search.prompts;

import std;
import isocmd.backend.units.size;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.frontend.tui.info.help;
import isocmd.backend.platform.posix;
import isocmd.backend.database.isoList;
import isocmd.backend.config.paths;
import isocmd.backend.database.storage;
import isocmd.frontend.tui.selection.select;
import isocmd.backend.text.caches;
import isocmd.backend.search.images.cache;
import isocmd.frontend.util.editor.lineEditor;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.util.prompts.pause;
import isocmd.frontend.util.terminal.syncOutput;
import isocmd.frontend.util.display.themes;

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

		const auto tc = getTheme();

		auto printHeading = [&](std::string_view heading) {
			std::cout << "\n" << tc.accent << "=== "
			          << heading << " ==="
			          << tc.reset << "\n\n";
		};

		auto printLabel = [&](std::string_view name, int width) {
			std::cout << tc.databaseLabel
			          << std::left << std::setw(width) << name
			          << std::right << tc.data;
		};

		auto printCache = [&](std::string_view name,
		                      std::string_view color,
		                      std::size_t count,
		                      int width = 7) {
			std::cout << color
			          << std::left << std::setw(width) << name
			          << std::right << " : "
			          << tc.data << count << tc.reset << "\n";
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

			constexpr int isoLabelWidth = 10;

			printLabel("Capacity:", isoLabelWidth);
			std::cout << formatDatabaseSize(fileSizeInBytes) << " / ";
			if (maxDatabaseSize) {
				const double usagePercentage = (fileSizeInBytes * 100.0) / maxDatabaseSize;
				std::cout << formatDatabaseSize(maxDatabaseSize) << " ("
				          << std::fixed << std::setprecision(1) << usagePercentage << "%)";
			} else {
				std::cout << "(N/A)";
			}
			std::cout << tc.reset << "\n";

			printLabel("Entries:", isoLabelWidth);
			std::cout << countNonEmptyLines(databaseFilePath)
			          << tc.reset << "\n";

			printLabel("Location:", isoLabelWidth);
			std::cout << "'" << databaseFilePath << "'"
			          << tc.reset << "\n";

			// History database
			printHeading("History Database");

			auto printHistory = [&](std::string_view name, const std::string& file, auto limit) {
				std::cout << tc.databaseLabel << name << " Entries: " << tc.data << countNonEmptyLines(file)
				          << "/" << limit << tc.reset << "\n"
				          << tc.databaseLabel << "Location: " << tc.data << "'" << file << "'" << tc.reset << "\n";
			};
			printHistory("Folder", GlobalState::historyFilePath, GlobalState::MAX_HISTORY_LINES);
			std::cout << "\n";
			printHistory("Filter", GlobalState::filterHistoryFilePath, GlobalState::MAX_HISTORY_PATTERN_LINES);

			printHeading("Cached Entries");
			const auto strings = GlobalCaches::transformationCache.size() + GlobalCaches::cachedParsesForUmount.size();
			printCache("STR", tc.stringCache, strings, 7);
			std::cout << "\n";
			printCache("ISO", tc.databaseLabel, isoListStore.view().size(), 7);

			for (const auto& info : imageFormats) {
				printCache(info.label, tc.databasePath, imageCaches.entry(info.format).files.size());
			}
		} catch (const std::filesystem::filesystem_error& e) {
			std::cerr
				<< "\n" << tc.failure
				<< "Error: Unable to access database file: "
				<< tc.warning << "'" << e.path1().string() << "'"
				<< tc.failure << ".\n" << tc.reset;
		}
	};

	pressEnterToReturnWithRepaint(render);
}

/**
 * @brief Prepares the terminal for an ISO database maintenance command.
 */
static void prepareIsoDatabaseCommand() {
	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();
}

/** @brief Name the cleared data at the start of a message or after "Error clearing". */
static std::string_view clearTargetName(DatabaseKind kind, bool sentenceStart) {
	if (kind == DatabaseKind::Iso) {
		return "ISO database";
	}
	if (kind == DatabaseKind::Folder) {
		return sentenceStart ? "Folder history" : "folder history";
	}
	return sentenceStart ? "Filter history" : "filter history";
}

/** @brief Clear once and replay the same result on terminal resize. */
static void clearDatabaseCommand(DatabaseKind kind, const std::function<void()>& repaintHeader) {
	prepareIsoDatabaseCommand();
	const auto db = getTheme();
	const auto result = clearDatabase(kind);
	const auto name = clearTargetName(kind, result == ClearResult::Cleared);
	if (result != ClearResult::Inaccessible && kind != DatabaseKind::Iso) {
		editorClearHistory();
	}
	bool firstDraw = true;
	pressEnterToContinueWithRepaint([&] {
		SyncOutput sync;
		if (!firstDraw && repaintHeader) {
			repaintHeader();
		}
		firstDraw = false;
		if (result == ClearResult::Cleared) {
			std::cout << "\n" << db.action << name << " cleared successfully.\033[J" << std::endl;
		} else {
			const auto reason = result == ClearResult::AlreadyEmpty ? "Already Empty" : "File Inaccessible";
			std::cerr << "\n" << db.failure << "Error clearing " << name << ": "
			          << db.warning << reason << db.failure << ".\033[J" << std::endl;
		}
	});
	if (kind == DatabaseKind::Iso && result != ClearResult::Inaccessible) {
		clearIsoDatabaseList();
	}
}

/**
 * @brief Handles commands common to both interactive search interfaces.
 */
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
		clearDatabaseCommand(input == "!clr_paths" ? DatabaseKind::Folder : DatabaseKind::Filter,
			repaintHeader);
		return true;
	}
	return false;
}

bool dispatchIsoSearchCommand(const std::string& input,
	const std::function<void()>& repaintHeader) {
	if (dispatchSharedSearchCommand(input, true, repaintHeader)) {
		return true;
	}
	if (input == "!clr") {
		clearDatabaseCommand(DatabaseKind::Iso, repaintHeader);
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
	std::string_view fileExtension,
	ImageFormat kind,
	const std::function<void()>& repaintHeader) {
	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	const UI::Theme dt = getTheme();
	const auto& activeCache = imageCaches.entry(kind).files;

	if (!list) {
		return;
	}

	if (activeCache.empty()) {
		bool firstDraw = true;

		auto render = [&] {
			SyncOutput sync;

			if (!firstDraw && repaintHeader) {
				repaintHeader();
			}
			firstDraw = false;

			std::cout << "\n" << dt.warning << "No cached " << fileExtension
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
 *
 * @param kind Active cache kind.
 * @param cacheType Display label for the cache.
 * @param repaintHeader Optional callback that redraws the caller's prompt.
 */
static void clearRamCache(ImageFormat kind, std::string_view cacheType,
	const std::function<void()>& repaintHeader) {
	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	const UI::Theme dt = getTheme();
	auto& cache = imageCaches.entry(kind).files;
	const bool cacheIsEmpty = cache.empty();
	if (!cacheIsEmpty) {
		std::vector<std::string>().swap(cache);
	}

	bool firstDraw = true;

	auto render = [&, cacheType, cacheIsEmpty] {
		SyncOutput sync;

		if (!firstDraw && repaintHeader) {
			repaintHeader();
		}
		firstDraw = false;

		if (cacheIsEmpty) {
			std::cout << "\n" << dt.warning << cacheType
			          << " cache is empty. Nothing to clear.\033[J"
			          << dt.reset << "\n";
		} else {
			std::cout << "\n" << dt.action << cacheType
			          << " cache cleared.\033[J"
			          << dt.reset << "\n";
		}
	};

	pressEnterToContinueWithRepaint(render);

	clearScrollBuffer();
}

bool dispatchImageSearchCommand(const std::string& input,
	const ImageFormatInfo& format, std::vector<std::string>& files,
	bool& list,
	std::shared_ptr<RefreshState> state,
	const std::function<void()>& repaintHeader) {
	if (dispatchSharedSearchCommand(input, false, repaintHeader)) {
		return true;
	}
	if (input == "!clr") {
		clearRamCache(format.format, format.label, repaintHeader);
		return true;
	}
	if (input == "ls") {
		list = true;
		ramCacheList(files, list, format.extensions, format.format, repaintHeader);
		if (!files.empty()) {
			selectForImageFiles(format, files, list, state);
		}
		return true;
	}
	return false;
}
