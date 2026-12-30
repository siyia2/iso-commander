// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file history.cpp
 * @brief Loading, deduplication and persistence of prompt history.
 */

module isocmd.frontend.tui.input.history;

import std;
import isocmd.backend.platform.posix;
import isocmd.frontend.util.editor.lineEditor;
import isocmd.backend.config.paths;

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
	if (!GlobalState::safeStatePath(filePath) || posix::lstat(filePath.c_str(), &fileInfo) != 0 ||
		!posix::isRegular(fileInfo.st_mode) || !fileInfo.st_size) {
		return true;
	}

	std::ifstream file(filePath);
	std::string line;
	while (std::getline(file, line)) {
		if (line.starts_with('/')) {
			return false;
		}
	}
	return true;
}

namespace {
	/** @brief Select the history file and its configured entry limit as a pair. */
	auto historySettings(HistoryKind kind) {
		using namespace GlobalState;
		if (kind == HistoryKind::FolderPath) {
			return std::tie(historyFilePath, MAX_HISTORY_LINES);
		}
		return std::tie(filterHistoryFilePath, MAX_HISTORY_PATTERN_LINES);
	}

	/**
	 * @brief Security: 08 — Validate history ownership before reading or truncating.
	 *
	 * Open without following the last symlink. Require a singly linked regular
	 * file owned by the effective user. Truncate only after obtaining the
	 * exclusive lock on that same descriptor.
	 */
	void withHistoryFile(const std::string& path, bool writing, auto process) {
		if (!GlobalState::safeStatePath(path)) {
			return;
		}
		const int flags = writing ? posix::kO_WRONLY | posix::kO_CREAT : posix::kO_RDONLY;
		const int fd = posix::open(path.c_str(), flags | posix::kO_NOFOLLOW | posix::kO_CLOEXEC | posix::kO_NONBLOCK, 0600);
		if (fd < 0) {
			return;
		}
		posix::Stat st{};
		if (posix::fstat(fd, &st) != 0 || !posix::isRegular(st.st_mode) || st.st_nlink != 1 ||
			st.st_uid != posix::geteuid() || posix::flock(fd, writing ? posix::kLOCK_EX : posix::kLOCK_SH) != 0) {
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
		if (writing) {
			std::fflush(file);
		}
		posix::flock(fd, posix::kLOCK_UN);
	}
} // namespace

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
	const auto [path, limit] = historySettings(kind);
	if (!limit || !GlobalState::safeStatePath(path) || !std::filesystem::exists(path)) {
		return;
	}
	withHistoryFile(path, false, [](std::FILE* file) {
		char buffer[4096];
		while (std::fgets(buffer, sizeof buffer, file)) {
			std::string_view line(buffer);
			if (line.ends_with('\n')) {
				line.remove_suffix(1);
			}
			if (!line.empty()) {
				editorAddHistory(line);
			}
		}
	});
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
	if (histList.empty() || maxLines == 0) {
		return finalLines;
	}

	std::unordered_set<std::string> seen;
	seen.reserve(maxLines);
	for (auto line : histList | std::views::reverse) {
		if (line.empty()) {
			continue;
		}

		if (kind == HistoryKind::FolderPath) {
			line.erase(std::unique(line.begin(), line.end(), [](char a, char b) {
				return a == '/' && b == '/';
			}), line.end());
		}

		if (seen.insert(line).second) {
			finalLines.push_back(std::move(line));
			if (finalLines.size() >= maxLines) {
				break;
			}
		}
	}

	std::reverse(finalLines.begin(), finalLines.end());
	return finalLines;
}

/**
 * @brief Saves the current line-editor history to a persistent file.
 *
 * Selects the path-history or filter-history file based on @p kind.
 * If the configured max lines for this history type is 0, history is
 * disabled: the in-memory list is cleared and the file on disk is left
 * untouched. Otherwise creates the parent directory if absent, opens the
 * file with creation mode 0600, validates its owner and takes an exclusive lock
 * (flock), and truncates it via ftruncate(). Iterates editorHistoryList() from
 * newest to oldest, deduplicating entries and stopping once maxLines unique
 * entries have been collected; the collected list is then reversed to
 * oldest-first file order and written. If editorHistoryList() is empty,
 * the file is still truncated to zero, so an empty in-memory history
 * legitimately wipes the file.
 *
 * A rejected privileged path clears the in-memory history and skips the save.
 * An open or lock failure prevents truncation of existing history.
 *
 * @param kind Selects folder-path or filter-term history.
 */
void saveHistory(HistoryKind kind) {
	const auto [path, limit] = historySettings(kind);
	if (!limit || !GlobalState::safeStatePath(path)) {
		return editorClearHistory();
	}

	const auto parent = std::filesystem::path(path).parent_path();
	if (!parent.empty() && !std::filesystem::exists(parent)) {
		std::filesystem::create_directories(parent);
	}
	withHistoryFile(path, true, [&](std::FILE* file) {
		for (const auto& line : collectUniqueHistoryLines(kind, limit)) {
			std::fprintf(file, "%s\n", line.c_str());
		}
	});
}
