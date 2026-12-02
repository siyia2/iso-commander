// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.core.uiState;

import std;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

namespace GlobalState {

	// Process-wide cache invalidation, configuration, CLI mode and signal lock.
	inline std::atomic<bool> isoListDirty{true};
	inline std::atomic<bool> isNonInteractive{false};
	inline std::size_t ITEMS_PER_PAGE          = 25;
	inline int lockFileDescriptor         = -1;

} // namespace GlobalState

} // extern "C++"
