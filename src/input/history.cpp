// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file history.cpp
 * @brief Loading, deduplication and persistence of prompt history.
 */

module isocmd.input.history;

import std;
import isocmd.platform.posix;
import isocmd.input.lineEditor.lineEditor;
import isocmd.core.paths;
import isocmd.input.terminalControl;
import isocmd.ui.interface.pausePrompts;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.display.themes;

/**
 * @brief Validates whether a folder-path history file is effectively empty.
 *
 * A file is considered empty if it is missing (stat fails), has zero size,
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

	posix::Stat fileInfo;
	if (posix::stat(filePath.c_str(), &fileInfo) != 0) return true;

	if (fileInfo.st_size == 0) return true;

	std::ifstream file(filePath);
	if (!file.is_open()) return true;

	bool hasNonWhitespace = false;
	bool hasEntryStartingWithSlash = false;
	std::string line;

	while (std::getline(file, line)) {
		for (char ch : line) {
			if (!std::isspace(static_cast<unsigned char>(ch))) {
				hasNonWhitespace = true;
				break;
			}
		}

		if (!line.empty() && line[0] == '/') {
			hasEntryStartingWithSlash = true;
		}
	}

	if (!hasNonWhitespace || !hasEntryStartingWithSlash) return true;

	return false;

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
void loadHistory(HistoryKind kind) {

	editorClearHistory();
	std::string targetFilePath = kind == HistoryKind::FolderPath ? GlobalState::historyFilePath : GlobalState::filterHistoryFilePath;
	std::size_t maxLines = kind == HistoryKind::FolderPath ? GlobalState::MAX_HISTORY_LINES : GlobalState::MAX_HISTORY_PATTERN_LINES;
	if (maxLines == 0) return;

	if (!std::filesystem::exists(targetFilePath)) return;

	int fd = posix::open(targetFilePath.c_str(), posix::kO_RDONLY);
	if (fd == -1) return;

	if (posix::flock(fd, posix::kLOCK_SH) == -1) {
		posix::close(fd);
		return;
	}

	std::FILE* f = posix::fdopen(fd, "r");
	if (f) {
		char buf[4096];
		while (std::fgets(buf, sizeof(buf), f)) {
			std::string line(buf);
			if (!line.empty() && line.back() == '\n')
				line.pop_back();
			if (!line.empty()) {
				editorAddHistory(line);
			}
		}
		posix::flock(fd, posix::kLOCK_UN);
		std::fclose(f);
	} else {
		posix::flock(fd, posix::kLOCK_UN);
		posix::close(fd);
	}

}

/**
 * @brief Ensures the parent directory of a target file path exists.
 *
 * If @p filePath has a non-empty parent directory that does not yet exist on
 * disk, creates the directory tree recursively.
 *
 * @param filePath Target file path whose parent directory should be checked.
 */
static void ensureParentDirectoryExists(const std::string& filePath) {

	const std::filesystem::path dirPath = std::filesystem::path(filePath).parent_path();
	if (!dirPath.empty() && !std::filesystem::exists(dirPath)) {
		std::filesystem::create_directories(dirPath);
	}

}

/**
 * @brief Opens, exclusively locks, and truncates a history file descriptor.
 *
 * Opens @p filePath with `O_WRONLY | O_CREAT` (mode `0644`), acquires a
 * blocking exclusive lock via `flock(LOCK_EX)`, and truncates the file to zero
 * bytes via `ftruncate()`. Releases resources and returns `-1` if any step
 * fails.
 *
 * @param filePath Path to the history file to open and lock.
 * @return Valid locked file descriptor on success, or `-1` on failure.
 */
static int openAndLockTruncatedFile(const std::string& filePath) {

	const int fd = posix::open(filePath.c_str(), posix::kO_WRONLY | posix::kO_CREAT, 0644);
	if (fd == -1) return -1;

	if (posix::flock(fd, posix::kLOCK_EX) == -1) {
		posix::close(fd);
		return -1;
	}

	if (posix::ftruncate(fd, 0) == -1) {
		posix::flock(fd, posix::kLOCK_UN);
		posix::close(fd);
		return -1;
	}

	return fd;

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

	const auto count = histList.size();

	std::unordered_set<std::string> seen;
	seen.reserve(maxLines);

	for (std::size_t i = count; i > 0; --i) {
		auto line = histList[i - 1];
		if (line.empty()) continue;

		if (kind == HistoryKind::FolderPath) {
			line.erase(std::unique(line.begin(), line.end(), [](char a, char b) {
				return a == '/' && b == '/';
			}), line.end());
		}

		if (seen.insert(line).second) {
			finalLines.push_back(line);
			if (finalLines.size() >= maxLines) break;
		}
	}

	std::reverse(finalLines.begin(), finalLines.end());
	return finalLines;

}

/**
 * @brief Writes lines to an already-locked file descriptor and releases the lock.
 *
 * Wraps @p fd in a `FILE*` stream (`"w"`), writes each line followed by a
 * newline, flushes the stream, unlocks @p fd, and closes the stream or
 * descriptor.
 *
 * @param fd    Open, exclusively locked file descriptor.
 * @param lines Lines to write to the file.
 */
static void writeLinesAndUnlock(int fd, const std::vector<std::string>& lines) {

	std::FILE* f = posix::fdopen(fd, "w");
	if (!f) {
		posix::flock(fd, posix::kLOCK_UN);
		posix::close(fd);
		return;
	}

	for (const auto& line : lines) {
		std::fprintf(f, "%s\n", line.c_str());
	}

	std::fflush(f);
	posix::flock(fd, posix::kLOCK_UN);
	std::fclose(f);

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
void saveHistory(HistoryKind kind) {

	const std::string& targetFilePath =
		kind == HistoryKind::FolderPath ? GlobalState::historyFilePath : GlobalState::filterHistoryFilePath;
	const std::size_t maxLines =
		kind == HistoryKind::FolderPath ? GlobalState::MAX_HISTORY_LINES : GlobalState::MAX_HISTORY_PATTERN_LINES;

	if (maxLines == 0) {
		editorClearHistory();
		return;
	}

	ensureParentDirectoryExists(targetFilePath);

	const int fd = openAndLockTruncatedFile(targetFilePath);
	if (fd == -1) return;

	const std::vector<std::string> finalLines = collectUniqueHistoryLines(kind, maxLines);
	writeLinesAndUnlock(fd, finalLines);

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
	if (!ofs) {
		auto render = [&] {

			SyncOutput sync;
			if (!firstDraw && repaintHeader) repaintHeader();
			firstDraw = false;

			std::cerr << "\n" << (hc.error)
			          << "Error clearing " << historyType << " database: "
			          << (hc.warning) << "File missing or inaccessible" << (hc.error) << "." << "\033[J" << std::endl;

		};
		pressEnterToContinueWithRepaint(render);
	} else {
		ofs.close();
		editorClearHistory();

		auto render = [&] {

			SyncOutput sync;
			if (!firstDraw && repaintHeader) repaintHeader();
			firstDraw = false;

			std::cout << "\n" << (hc.highlight)
			          << historyType << " database cleared successfully.\033[J" << std::endl;

		};
		pressEnterToContinueWithRepaint(render);
	}

}
