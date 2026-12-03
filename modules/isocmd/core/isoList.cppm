// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.core.isoList;

import std;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

namespace GlobalState {

	// Global vector state
	extern std::vector<std::string> globalIsoFileList;

} // namespace GlobalState

} // extern "C++"
