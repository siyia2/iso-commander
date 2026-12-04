// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.core.globalMutexes;

import std;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

//=======================================
//          GLOBAL  MUTEXES
//=======================================
namespace GlobalMutexes {

	// Protects operation result and search diagnostic sets.
	inline std::mutex resultSetsMutex;

	// Protects file counts in searchImage.cpp and searchIso.cpp.
	inline std::mutex searchCountMutex;

	// --- Global State Mutexes ---
	inline std::mutex isoListMutex;

}

} // extern "C++"
