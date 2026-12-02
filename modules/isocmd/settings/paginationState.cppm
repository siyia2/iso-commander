// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.settings.paginationState;

import std;

export extern "C++" {
namespace GlobalState {
	inline std::size_t ITEMS_PER_PAGE = 25;
}
}
