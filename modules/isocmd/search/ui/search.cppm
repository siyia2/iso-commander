// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.search.ui.search;

import std;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

/**
 * @brief scope guard for line-editor session state during search operations.
 *
 * This class ensures that the line editor's completion function and custom keybindings
 * are safely restored to their default or previous states upon exiting the scope,
 * regardless of how that scope terminates (e.g., successful return or error handling).
 *
 * @details On construction, it captures the current line editor completion function.
 * On destruction, it restores the captured completion function, resets specific
 * keybindings (Tab/Form Feed), clears the history buffer, resets line editor
 * pagination via @c resetLineEditorPagination(), and executes
 * @c reset_custom_keybindingsForSearches() to clean up search-specific configurations.
 *
 * @note Designed for search-focused logic (e.g., @c refreshForDatabase and
 * @c promptImageSearch). Do not use this for selection
 * menus, which require @c reset_custom_keybindingsForSelect.
 */
class SearchLineEditorGuard {
public:
	SearchLineEditorGuard();
	~SearchLineEditorGuard();

	SearchLineEditorGuard(const SearchLineEditorGuard&) = delete;
	SearchLineEditorGuard& operator=(const SearchLineEditorGuard&) = delete;

private:
	// Native editor completion callback, spelled out to avoid an internal header dependency.
	std::vector<std::string> (*oldCompletion_)(std::string_view, int, int);
};

/**
 * SEARCH DOCUMENTATION & HELP
 */

/**
 * @brief Displays usage help for directory-related prompts.
 * @param isCpMv     True for Copy/Move prompts, false for ISO search prompts.
 * @param import2ISO True for database import, false for image conversion (ignored if @p isCpMv).
 * @param isCopy     True for Copy, false for Move; selects the tips (only used if @p isCpMv).
 */
void helpSearches(bool isCpMv, bool import2ISO, bool isCopy = true);

/**
 * DATABASE MANAGEMENT & TELEMETRY
 */

/**
 * @brief Displays persistent database, history and RAM-cache statistics.
 * @param databaseFilePath Path to the ISO database text file.
 * @param maxDatabaseSize Maximum database size in bytes.
 */
void displayDatabaseStatistics(
    const std::string& databaseFilePath,
    std::uintmax_t maxDatabaseSize
);

/**
 * @brief Dispatches interactive database maintenance commands.
 *
 * Handles *stats, !clr, !clr_paths and !clr_filter from the
 * Import2ISO search input field.
 */
void dispatchDatabaseCommands(
    const std::string& inputSearch,
    const std::function<void()>& repaintHeader
);

} // extern "C++"
