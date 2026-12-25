// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file stringCaches.cppm
 * @brief Thread-local caches for path transformations and display strings.
 */

export module isocmd.common.infra.stringCaches;

import std;

export {
	/** @brief Allow cache lookups by string view without allocating a temporary string. */
	struct StringViewHash {
		using is_transparent = void;

		/**
		 * @brief Hash the string contents for heterogeneous cache lookup.
		 */
		std::size_t operator()(std::string_view sv) const { return std::hash<std::string_view>{}(sv); }

		/**
		 * @brief Hash the string contents for heterogeneous cache lookup.
		 */
		std::size_t operator()(const std::string& s) const { return std::hash<std::string>{}(s); }
	};

	namespace GlobalCaches {
		/** @brief Thread-local cache of string transformation results. */
		extern thread_local std::unordered_map<
			std::string,
			std::string,
			StringViewHash,
			std::equal_to<>
		> transformationCache;

		/** @brief Thread-local cache of parsed unmount entries. */
		extern thread_local std::unordered_map<
			std::string,
			std::tuple<std::string, std::string, std::string>,
			StringViewHash,
			std::equal_to<>
		> cachedParsesForUmount;
	} // namespace GlobalCaches
}
