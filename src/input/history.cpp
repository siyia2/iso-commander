// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file history.cpp
 * @brief Loading, deduplication and persistence of prompt history.
 */

module isocmd.input.history;

import std;
import isocmd.platform.posix;
import isocmd.input.lineEditor.lineEditor;
import isocmd.infra.paths;
import isocmd.input.terminalControl;
import isocmd.ui.interface.pausePrompts;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.display.themes;

static bool hasHistoryData(const std::string& path) {
	posix::Stat info;
	return posix::stat(path.c_str(), &info) == 0 && posix::isRegular(info.st_mode) && info.st_size > 0;
}

/**
 * @brief Validates whether a folder-path history file is effectively empty.
 *
 * A file is considered empty if missing, nonregular, zero-sized,
 * contains only whitespace, or contains no line whose first character is a
 * forward slash. A line is considered a valid path entry only if its very
 * first byte is '/'; lines with leading whitespace before '/' do not count.
 *
 * @param filePath The filesystem path to the history file.
 * @return true  If the file is missing, empty, or contains no valid path entry.
 * @return false If the file contains at least one non-whitespace line and at
 *               least one line starting with '/'.
 */
bool isHistoryFileEmpty(const std::string& filePath) {

	if (!hasHistoryData(filePath)) return true;
	std::ifstream file(filePath);
	std::string line;
	while (std::getline(file, line))
		if (line.starts_with('/')) return false;
	return true;

}

namespace {

	/** @brief Select the history file and its configured entry limit as a pair. */
	auto historySettings(HistoryKind kind) {

		using namespace GlobalState;
		if (kind == HistoryKind::FolderPath) return std::tie(historyFilePath, MAX_HISTORY_LINES);
		return std::tie(filterHistoryFilePath, MAX_HISTORY_PATTERN_LINES);

	}

	/** @brief Share the lock and stream lifetime. Only truncate after exclusive acquisition. */
	void withHistoryFile(const std::string& path, bool writing, auto process) {

		const int flags = writing ? posix::kO_WRONLY | posix::kO_CREAT : posix::kO_RDONLY;
		const int fd = posix::open(path.c_str(), flags, 0644);
		if (fd < 0) return;
		if (posix::flock(fd, writing ? posix::kLOCK_EX : posix::kLOCK_SH) != 0) {
			posix::close(fd);
			return;
		}

		const bool ready = !writing || posix::ftruncate(fd, 0) == 0;
		std::FILE* file = ready ? posix::fdopen(fd, writing ? "w" : "r") : nullptr;
		if (!file) {
			posix::flock(fd, posix::kLOCK_UN);
			posix::close(fd);
			return;
		}
		const auto close = [](std::FILE* f) { std::fclose(f); };
		std::unique_ptr<std::FILE, decltype(close)> stream(file, close);
		process(file);
		if (writing) std::fflush(file);
		posix::flock(fd, posix::kLOCK_UN);

	}

}

static void readHistoryLines(std::FILE* file) {
	char buffer[4096];
	while (std::fgets(buffer, sizeof buffer, file)) {
		std::string_view line(buffer);
		if (line.ends_with('\n')) line.remove_suffix(1);
		if (!line.empty()) editorAddHistory(line);
	}
}

/**
 * @brief Loads history from a file into the native line editor buffer.
 *
 * Always calls editorClearHistory() on entry, so the in-memory list is reset
 * regardless of the max-lines setting. Selects the path-history or
 * filter-history file based on @p kind and reads it under a shared
 * advisory lock (flock). If the configured max lines for this history type
 * is 0, history is disabled: the (already cleared) in-memory list is left
 * empty and the file on disk is not touched. If the file does not exist,
 * returns after the in-memory clear.
 *
 * Lines longer than 4095 bytes are effectively split across multiple
 * editorAddHistory() calls because fgets() reads at most sizeof(buf)-1 bytes.
 *
 * @param kind Selects folder-path or filter-term history.
 */
std::optional<std::filesystem::filesystem_error> loadHistory(HistoryKind kind) {

	editorClearHistory();
	const auto [path, limit] = historySettings(kind);
	if (!limit) return {};
	std::error_code ec;
	if (!std::filesystem::exists(path, ec)) {
		if (ec) return std::filesystem::filesystem_error("status", path, ec);
		return {};
	}
	withHistoryFile(path, false, readHistoryLines);
	return {};

}

/**
 * @brief Collects deduplicated history entries in oldest-first order.
 *
 * Reads the current line-editor history list from newest to oldest, skips
 * empty entries, deduplicates lines, stops once @p maxLines unique entries are
 * gathered, and reverses the result to oldest-first order.
 *
 * Repeated path separators are collapsed before deduplication for folder history.
 *
 * @param kind Selects folder-path or filter-term history.
 * @param maxLines Maximum number of unique history entries to retain.
 * @return Vector of history lines ordered from oldest to newest.
 */
static std::vector<std::string> collectUniqueHistoryLines(HistoryKind kind, std::size_t maxLines) {

	std::vector<std::string> finalLines;
	const auto& histList = editorHistoryList();
	if (histList.empty() || maxLines == 0) return finalLines;

	std::unordered_set<std::string> seen;
	seen.reserve(maxLines);
	for (auto line : histList | std::views::reverse) {
		if (line.empty()) continue;

		if (kind == HistoryKind::FolderPath) {
			line.erase(std::unique(line.begin(), line.end(), [](char a, char b) {
				return a == '/' && b == '/';
			}), line.end());
		}

		if (seen.insert(line).second) {
			finalLines.push_back(std::move(line));
			if (finalLines.size() >= maxLines) break;
		}
	}

	std::reverse(finalLines.begin(), finalLines.end());
	return finalLines;

}

static std::optional<std::filesystem::filesystem_error> prepareHistoryDirectory(const std::string& path) {
	const auto parent = std::filesystem::path(path).parent_path();
	std::error_code ec;
	if (!parent.empty() && !std::filesystem::exists(parent, ec)) {
		if (ec) return std::filesystem::filesystem_error("status", parent, ec);
		std::filesystem::create_directories(parent, ec);
		if (ec) return std::filesystem::filesystem_error("cannot create directories", parent, ec);
	}
	return {};
}

/**
 * @brief Saves the current line-editor history to a persistent file.
 *
 * Selects the path-history or filter-history file based on @p kind.
 * If the configured max lines for this history type is 0, history is
 * disabled: the in-memory list is cleared and the file on disk is left
 * untouched. Otherwise creates the parent directory if absent, opens the
 * file with O_WRONLY | O_CREAT (mode 0644), takes an exclusive advisory lock
 * (flock), and truncates it via ftruncate(). Iterates editorHistoryList() from
 * newest to oldest, deduplicating entries and stopping once maxLines unique
 * entries have been collected; the collected list is then reversed to
 * oldest-first file order and written. If editorHistoryList() is empty,
 * the file is still truncated to zero, so an empty in-memory history
 * legitimately wipes the file.
 *
 * Any failure in open(), flock(), or ftruncate() returns without modifying
 * the file or the in-memory history.
 *
 * @param kind Selects folder-path or filter-term history.
 */
std::optional<std::filesystem::filesystem_error> saveHistory(HistoryKind kind) {

	const auto [path, limit] = historySettings(kind);
	if (!limit) {
		editorClearHistory();
		return {};
	}

	if (auto error = prepareHistoryDirectory(path)) return error;
	withHistoryFile(path, true, [&](std::FILE* file) {
		for (const auto& line : collectUniqueHistoryLines(kind, limit))
			std::fprintf(file, "%s\n", line.c_str());
	});
	return {};

}

/**
 * @brief Clears the specified history database file and the current session history.
 *
 * Ignores SIGINT and disables Ctrl-D handling, then resolves the theme and
 * dispatches on @p inputSearch:
 *   "!clr_paths"  — targets the folder-path history file
 *   "!clr_filter" — targets the filter-term history file
 *   anything else — prints an invalid-command error to std::cerr and returns
 *                   without prompting or modifying anything
 *
 * The target file is derived from $HOME/.local/share/isocmd/database/ rather
 * than GlobalState::historyFilePath / filterHistoryFilePath; this is a
 * hardcoded path that assumes those globals point at the same location.
 * The file is truncated via std::ofstream with trunc; on success
 * editorClearHistory() is called immediately (not from inside the render lambda),
 * and on failure nothing in memory is cleared.
 *
 * The success or failure message is rendered via a `render` lambda so it can
 * be replayed by the resize watcher and the press-Enter prompt without drift.
 * The side effects (file truncation and, on success, editorClearHistory) happen
 * exactly once before the render lambda is first invoked; subsequent replays
 * only redraw. repaintHeader is skipped on the first draw because the prompt
 * is still visible, and invoked on later (resize) redraws.
 *
 * @param inputSearch   The command string ("!clr_paths" or "!clr_filter");
 *                      any other value produces an error message and returns.
 * @param repaintHeader Callback invoked to repaint the screen header on
 *                      redraws after the first; may be empty.
 */
void clearHistory(const std::string& inputSearch,
	const std::function<void()>& repaintHeader) {

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	auto hc = resolveDatabaseTheme();

	const std::string basePath = std::string(std::getenv("HOME")) + "/.local/share/isocmd/database/";
	std::string filePath;
	std::string historyType;

	if (inputSearch == "!clr_paths") {
		filePath = basePath + "iso_commander_path_database.txt";
		historyType = "FolderPath";
	} else if (inputSearch == "!clr_filter") {
		filePath = basePath + "iso_commander_filter_database.txt";
		historyType = "FilterTerm";
	} else {
		std::cerr << "\n" << (hc.error) << "Invalid command: "
		          << (hc.warning) << "'" << inputSearch << "'"
		          << (hc.error) << ".\033[J" << std::endl;
		return;
	}

	// First draw: the prompt is still on screen. Later draws
	// (resize repaints) come after a clear, so redraw the header.
	bool firstDraw = true;

	std::ofstream ofs(filePath, std::ofstream::out | std::ofstream::trunc);
	const bool cleared = ofs.is_open();
	if (cleared) {
		ofs.close();
		editorClearHistory();
	}
	pressEnterToContinueWithRepaint([&] {
		SyncOutput sync;
		if (!firstDraw && repaintHeader) repaintHeader();
		firstDraw = false;
		if (cleared)
			std::cout << "\n" << hc.highlight << historyType << " database cleared successfully.\033[J" << std::endl;
		else
			std::cerr << "\n" << hc.error << "Error clearing " << historyType << " database: "
			          << hc.warning << "File missing or inaccessible" << hc.error << ".\033[J" << std::endl;
	});

}
