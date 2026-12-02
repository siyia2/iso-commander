// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.app.instanceLockState;

import std;

export extern "C++" {
namespace GlobalState {
	inline int lockFileDescriptor = -1;
}
}
