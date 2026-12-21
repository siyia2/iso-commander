// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file search.cppm
 * @brief Interactive search prompts, commands and progress display.
 */

export module isocmd.search.ui.search;

import std;
import isocmd.infra.refreshState;
import isocmd.converters.shared.imageFormat;

export {

	/**
	 * @brief Interactive recursive import using FolderPath history.
	 */
	void refreshForDatabase();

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
		/**
		 * @brief Saves the current line-editor completion hook for later restoration.
		 */
		SearchLineEditorGuard();

		/**
		 * @brief Restores line-editor state when leaving the directory-search prompt.
		 */
		~SearchLineEditorGuard();

		/**
		 * @brief Disallow copy construction of this SearchLineEditorGuard instance.
		 */
		SearchLineEditorGuard(const SearchLineEditorGuard&) = delete;

		/**
		 * @brief Disallow copy assignment of this SearchLineEditorGuard instance.
		 */
		SearchLineEditorGuard& operator=(const SearchLineEditorGuard&) = delete;

	private:
		// Native editor completion callback, spelled out to avoid an internal header dependency.
		std::vector<std::string> (*oldCompletion_)(std::string_view, int, int);
	};

	/**
	 * @brief Reprints the search prompt header and typed line during a repaint.
	 */
	void printRepaintedCallerPrompt(const std::string& header,
		const std::string& typedLine,
		const std::string& resetColor);

	/**
	 * @brief Runs a search coordinator while the calling UI thread renders progress.
	 *
	 * Repaints the caller prompt and exact counter on resize, including while
	 * workers publish no progress. Updates are limited to one per 16 ms during
	 * traversal. The operation must not access the terminal or line editor;
	 * the coordinator joins before returning.
	 * @return A startup error if the operation could not be launched, otherwise success.
	 */
	[[nodiscard]] std::error_code runSearchWithProgress(const std::function<void()>& operation,
		const std::atomic<std::size_t>& totalFiles,
		const std::function<void()>& repaintPrompt);

	/**
	 * @brief Handles ISO search commands and consumes whitespace-only input.
	 * @return True when the input was handled; false for ordinary path input.
	 */
	bool dispatchIsoSearchCommand(const std::string& input,
		const std::function<void()>& repaintHeader);

	/**
	 * @brief Handles image search commands, including cache clearing and listing.
	 * @return True when the input was handled; false for ordinary path input.
	 */
	bool dispatchImageSearchCommand(const std::string& input,
		ImageFormat kind,
		std::string_view formatLabel,
		const std::string& fileExtension,
		std::vector<std::string>& files,
		const std::string& fileType,
		bool& list,
		std::shared_ptr<RefreshState> state,
		const std::function<void()>& repaintHeader);

	/**
	 * @brief Collect search roots, populate the image cache and offer the discovered files for conversion.
	 */
	void promptImageSearch(const std::string& fileTypeChoice, std::shared_ptr<RefreshState> state);

}
