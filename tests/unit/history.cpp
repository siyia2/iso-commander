// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file history.cpp
 * @brief Checks separate line editor histories, persistence, deduplication and limits.
 */

#include "../common/testHarness.h"

import isocmd.frontend.util.editor.lineEditor;
import isocmd.backend.config.paths;
import isocmd.frontend.tui.input.history;

namespace isocmd_tests {
	/**
	 * @brief Exercise line-editor history persistence and limits.
	 */
	void historyPersistence() {
		const char* home = std::getenv("HOME"), *sandbox = std::getenv("ISOCMD_TEST_SANDBOX");
		CHECK(home && sandbox && fs::path(home) == fs::path(sandbox)/"home");
		const fs::path path = GlobalState::historyFilePath, filter = GlobalState::filterHistoryFilePath;
		CHECK(path.parent_path() == fs::path(home)/".local/share/isocmd/database");
		CHECK(filter.parent_path() == path.parent_path());
		struct Restore {
			int paths = GlobalState::MAX_HISTORY_LINES, patterns = GlobalState::MAX_HISTORY_PATTERN_LINES;

			// Restore the state saved before the fixture ran.
			~Restore() {
				editorClearHistory(); GlobalState::MAX_HISTORY_LINES = paths; GlobalState::MAX_HISTORY_PATTERN_LINES = patterns;
			}
		} restore;
		editorClearHistory();
		HistoryKind mode = HistoryKind::FolderPath; GlobalState::MAX_HISTORY_LINES = 2;
		CHECK(isHistoryFileEmpty(path.string()));
		editorAddHistory("/first"); editorAddHistory("/second"); editorAddHistory("/third"); editorAddHistory("/second");
		saveHistory(mode); CHECK(readFile(path) == "/third\n/second\n");
		editorClearHistory(); editorAddHistory("stale"); loadHistory(mode);
		CHECK(editorHistoryList().size() == 2 && std::string(editorHistoryList()[0]) == "/third" && std::string(editorHistoryList()[1]) == "/second");
		CHECK(!isHistoryFileEmpty(path.string()));
		editorClearHistory();
		editorAddHistory("/home/"); editorAddHistory("/mnt//Data///;/home//"); editorAddHistory("/home///");
		saveHistory(mode); CHECK(readFile(path) == "/mnt/Data/;/home/\n/home/\n");
		editorClearHistory(); editorAddHistory("/third"); editorAddHistory("/second"); saveHistory(mode);
		mode = HistoryKind::FilterTerm; GlobalState::MAX_HISTORY_PATTERN_LINES = 1;
		editorClearHistory(); editorAddHistory("foo"); editorAddHistory("a//b"); saveHistory(mode);
		CHECK(readFile(filter) == "a//b\n");
		editorAddHistory("bar"); saveHistory(mode);
		CHECK(readFile(filter) == "bar\n" && readFile(path) == "/third\n/second\n");
		loadHistory(mode); CHECK(editorHistoryList().size() == 1 && std::string(editorHistoryList()[0]) == "bar");
		GlobalState::MAX_HISTORY_PATTERN_LINES = 0; editorAddHistory("ignored"); saveHistory(mode);
		CHECK(editorHistoryList().size() == 0 && readFile(filter) == "bar\n");
		editorAddHistory("ignored"); loadHistory(mode); CHECK(editorHistoryList().size() == 0);
		mode = HistoryKind::FolderPath; writeFile(path, " \nrelative\n /leading-space\n"); CHECK(isHistoryFileEmpty(path.string()));
		editorClearHistory(); saveHistory(mode); CHECK(readFile(path).empty());
		fs::remove(path);
		fs::create_symlink(filter, path);
		editorAddHistory("/replacement");
		saveHistory(mode);
		CHECK(readFile(filter) == "bar\n");
		CHECK(fs::is_symlink(path));
		fs::remove(path); fs::remove(filter); editorAddHistory("stale"); loadHistory(mode); CHECK(editorHistoryList().size() == 0);
	}
} // namespace isocmd_tests
