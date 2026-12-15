// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file listLoader.cppm
 * @brief Loading of ISO, mounted image and conversion lists.
 */

export module isocmd.ui.display.listLoader;

import std;
import isocmd.core.sharedRefreshState;

export {

	/**
	 * @brief Loads and displays the ISO list from the database / cache.
	 */
	bool loadAndDisplayIso(
		std::vector<std::string> &filteredFiles,
		bool &isFiltered,
		const std::string &listSubType,
		bool &resetFilterAfterOperation,
		std::vector<std::string> &pendingIndices,
		bool &hasPendingSelection,
		std::size_t &currentPage,
		std::size_t &originalPage,
		std::shared_ptr<RefreshState> state
	);

	/**
	 * @brief Loads and displays currently mounted ISOs.
	 */
	bool loadAndDisplayMountedISOs(
		std::vector<std::string> &isoDirs,
		std::vector<std::string> &filteredFiles,
		bool &isFiltered,
		bool &resetFilterAfterOperation,
		std::vector<std::string> &pendingIndices,
		bool &hasPendingSelection,
		std::size_t &currentPage,
		std::size_t &originalPage,
		std::shared_ptr<RefreshState> state
	);

	/**
	 * @brief Loads and displays non-ISO image files (MDF, NRG, DAA/GBI, UIF, B5I/BWI, CDI, PDI, BIN/IMG)
	 * for conversion.
	 */
	void loadAndDisplayImageFiles(
		std::vector<std::string> &files,
		const std::string &fileType,
		bool &needsSorting,
		bool &isFiltered,
		bool &list,
		std::vector<std::string> &pendingIndices,
		bool &hasPendingSelection,
		std::size_t &currentPage,
		std::shared_ptr<RefreshState> state
	);

}
