// SPDX-License-Identifier: GPL-3.0-or-later

/** @file traversal.cppm
 * @brief Shared root grouping and recursive traversal for ISO and image searches.
 */

export module isocmd.backend.search.traversal;

import std;
import isocmd.backend.search.reporting;

export {
	/** @brief An explicit root and the subpaths it may cover. */
	struct SearchGroup {
		std::string root;
		std::unordered_set<std::string> descendants;
	};

	/** @brief Group normalized roots without dropping explicitly requested subpaths. */
	std::vector<SearchGroup> groupSearchPaths(const std::vector<std::string>& paths);

	/** @brief Follow explicit roots, skip nested links and scan explicit descendants separately. */
	void traverseSearchGroup(SearchGroup group, const SearchCallbacks& callbacks,
		std::atomic<std::size_t>& totalFiles,
		const std::function<void(const std::filesystem::path&)>& visit,
		int maxDepth = -1, bool collectDetails = true);
}
