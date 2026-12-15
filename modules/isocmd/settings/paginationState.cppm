// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file paginationState.cppm
 * @brief Configurable number of entries displayed per page.
 */

export module isocmd.settings.paginationState;

import std;

export {
	namespace GlobalState {
		inline std::size_t ITEMS_PER_PAGE = 25;
	}
}
