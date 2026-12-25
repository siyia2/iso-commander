// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file stringCaches.cpp
 * @brief Thread-local storage for cached string transformations.
 */

module isocmd.common.infra.stringCaches;

import std;

namespace GlobalCaches {
	/** @brief Thread-local cache of string transformation results. */
	thread_local std::unordered_map<
		std::string,
		std::string,
		StringViewHash,
		std::equal_to<>
	> transformationCache;

	/** @brief Thread-local cache of parsed unmount entries. */
	thread_local std::unordered_map<
		std::string,
		std::tuple<std::string, std::string, std::string>,
		StringViewHash,
		std::equal_to<>
	> cachedParsesForUmount;
} // namespace GlobalCaches
