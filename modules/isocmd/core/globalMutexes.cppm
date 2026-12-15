// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file globalMutexes.cppm
 * @brief Mutexes protecting shared application data.
 */

export module isocmd.core.globalMutexes;

import std;

export {

	//=======================================
	//          GLOBAL  MUTEXES
	//=======================================
	namespace GlobalMutexes {

		// Protects operation result and search diagnostic sets.
		inline std::mutex resultSetsMutex;

		// --- Global State Mutexes ---
		inline std::mutex isoListMutex;

	}

}
