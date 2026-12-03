// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.database.isoListState;

import std;

export extern "C++" {
namespace GlobalState {
	inline std::atomic<bool> isoListDirty{true};
}
}
