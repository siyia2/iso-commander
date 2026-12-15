// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file isoListState.cppm
 * @brief Dirty flag for reloading the in-memory ISO list.
 */

export module isocmd.database.isoListState;

import std;

export {
	namespace GlobalState {
		inline std::atomic<bool> isoListDirty{true};
	}
}
