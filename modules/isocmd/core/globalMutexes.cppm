// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.core.globalMutexes;

import std;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

//=======================================
//          GLOBAL  MUTEXES
//=======================================
namespace GlobalMutexes {

	// Protects verbose result sets.
	inline std::mutex globalSetsMutex;

	// Protects file counts in searchImage.cpp and searchIso.cpp.
	inline std::mutex couNtMutex;

	// --- Global State Mutexes ---
	inline std::mutex updateListMutex;

}

} // extern "C++"
