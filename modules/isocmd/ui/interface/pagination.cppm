// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file pagination.cppm
 * @brief Page navigation and list display controls.
 */

export module isocmd.ui.interface.pagination;

import std;

export {

	/**
	 * @brief Renders a paginated list and captures one line of user input.
	 */
	std::string handlePaginatedDisplay(
		const std::vector<std::string>& entries,
		const std::string& promptPrefix,
		const std::string& promptSuffix,
		const std::function<void()>& setupEnvironmentFn,
		bool& isPageTurn,
		std::size_t& currentPage,
		bool disableTabCompletion = false
	);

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
