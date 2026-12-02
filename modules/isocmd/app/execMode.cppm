// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.app.execMode;

import std;

export extern "C++" {
namespace GlobalState {
	inline std::atomic<bool> isNonInteractive{false};
}
}
