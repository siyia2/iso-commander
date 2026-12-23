// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file pagination.cppm
 * @brief Page navigation and list display controls.
 */

export module isocmd.ui.interaction.pagination;

import std;

export {

	/**
	 * @brief Distinguish invalid jumps and page boundaries from ordinary input.
	 */
	enum class PageAction { Input, Boundary, Invalid, Selected };

	/**
	 * @brief Apply a page command to a zero-based position.
	 * The primary list retains its signed integer limit for direct jumps.
	 */
	PageAction navigatePage(std::string_view command, std::size_t total, std::size_t& page,
		bool signedJump = false);

	/**
	 * @brief Fits selected ISO display paths to the current page and reads one line of input.
	 */
	std::string handlePaginatedDisplay(
		const std::vector<std::string>& entries,
		const std::string& finalPrompt,
		const std::function<void(bool)>& setupEnvironmentFn,
		std::size_t& currentPage,
		bool disableTabCompletion = false
	);

	/** @brief Borrow page count and current position so navigation updates the caller's view. */
	struct PaginationPosition {
		std::size_t& totalPages;
		std::size_t& currentPage;
	};

	/**
	 * @brief Handles pagination keys, help ('?'), and display toggles ('*', '~').
	 */
	bool processPaginationHelpAndDisplay(
		const std::string& inputString,
		PaginationPosition position,
		bool& isFiltered,
		bool& needsScreenClear,
		const std::string& operation,
		bool& needsSorting,
		std::atomic<bool>* isAtISOList,
		std::vector<std::string>& filteredFiles,
		std::atomic<bool>* filteringIndicator = nullptr
	);

}
