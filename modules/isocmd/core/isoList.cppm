// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file isoList.cppm
 * @brief In-memory ISO paths shared by list operations.
 */

export module isocmd.core.isoList;

import std;

export {

	namespace GlobalState {

		// Protects the shared ISO list.
		inline std::mutex isoListMutex;

		// Global vector state
		inline std::vector<std::string> globalIsoFileList;

	} // namespace GlobalState

}
