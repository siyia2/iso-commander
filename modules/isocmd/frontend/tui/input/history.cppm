// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file history.cppm
 * @brief Persistent prompt history and entry limits.
 */

export module isocmd.frontend.tui.input.history;

import std;

export {
	/** @brief Choose the shared folder history or the separate filter history. */
	enum class HistoryKind { Folder, Filter };

	/**
	 * @brief Loads history from a file into the native line editor buffer.
	 */
	void loadHistory(HistoryKind kind);

	/**
	 * @brief Persist the selected history with its configured entry limit.
	 */
	void saveHistory(HistoryKind kind);

	/**
	 * Validation for history state
	 */
	/**
	 * @brief Check whether folder history lacks a line starting with a slash.
	 */
	bool isHistoryFileEmpty(const std::string& filePath);
}
