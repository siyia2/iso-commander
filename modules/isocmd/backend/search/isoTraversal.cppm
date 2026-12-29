// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file isoTraversal.cppm
 * @brief ISO directory traversal and search result collection.
 */

export module isocmd.backend.search.isoTraversal;

import std;
import isocmd.backend.search.traversal;
import isocmd.backend.search.reporting;

export {
	/** @brief Append matches from a tree and its explicit descendants without repeated recursion. */
	void scanIsoGroup(SearchGroup group, std::vector<std::string>& isoFiles,
		std::atomic<std::size_t>& totalFiles, std::mutex& traverseFilesMutex,
		int maxDepth, bool collectDetails, const SearchCallbacks& callbacks);

	/**
	 * @brief Recursively discovers ISO paths, appending under the supplied mutex.
	 *
	 * The first filesystem error ends this root and retains earlier matches.
	 * A negative maxDepth allows unlimited traversal. collectDetails enables
	 * regular-file counting and filesystem error notifications. Cancellation is
	 * observed regardless of collectDetails and is never reset by this function.
	 */
	void discoverIsoFiles(const std::filesystem::path& path,
		std::vector<std::string>& isoFiles,
		std::atomic<std::size_t>& totalFiles,
		std::mutex& traverseFilesMutex, int maxDepth, bool collectDetails,
		const SearchCallbacks& callbacks = {});

	/** @brief Collect a grouped ISO scan in a dedicated result buffer, cleared on cancellation. */
	void discoverIsoPaths(const std::vector<std::string>& paths, std::vector<std::string>& files,
		std::atomic<std::size_t>& total, const SearchCallbacks& callbacks, int maxDepth = -1);
}
