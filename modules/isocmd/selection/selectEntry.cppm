// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file selectEntry.cppm
 * @brief Selection entry points for interactive list operations.
 */

export module isocmd.selection.selectEntry;

import std;
import isocmd.infra.sharedRefreshState;

export {

	/**
	 * @brief Opens the interactive ISO selection screen.
	 */
	void selectForIsoFiles(const std::string& operation,
		std::vector<std::thread>& backgroundThreads,
		std::shared_ptr<RefreshState> refreshState);

	/**
	 * @brief Opens the interactive image selection screen for conversion.
	 */
	void selectForImageFiles(const std::string& fileType, std::vector<std::string>& files,
		bool& list, std::shared_ptr<RefreshState> state);

}
