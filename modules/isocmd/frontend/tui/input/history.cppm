// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file history.cppm
 * @brief Persistent prompt history and entry limits.
 */

export module isocmd.frontend.tui.input.history;

import std;

export {
	/** @brief Choose the shared folder history or the separate filter history. */
	enum class HistoryKind { FolderPath, FilterTerm };

	/**
	 * @brief Loads history from a file into the native line editor buffer.
	 */
	void loadHistory(HistoryKind kind);

	/**
	 * @brief Persist the selected history with its configured entry limit.
	 */
	void saveHistory(HistoryKind kind);

	/**
	 * @brief Clear the specified history and report the result.
	 */
	void clearHistory(const std::string& inputSearch,
		const std::function<void()>& repaintHeader);

	/**
	 * Validation for history state
	 */
	/**
	 * @brief Validates whether a folder-path history file is effectively empty.
	 */
	bool isHistoryFileEmpty(const std::string& filePath);
}
