// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file stringCaches.cpp
 * @brief Thread-local storage for cached string transformations.
 */

module isocmd.core.stringCaches;

import std;

namespace GlobalCaches {
	thread_local std::unordered_map<
		std::string,
		std::string,
		StringViewHash,
		std::equal_to<>
	> transformationCache;
	thread_local std::unordered_map<
		std::string,
		std::tuple<std::string, std::string, std::string>,
		StringViewHash,
		std::equal_to<>
	> cachedParsesForUmount;
}
