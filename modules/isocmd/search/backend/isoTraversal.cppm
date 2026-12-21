// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file isoTraversal.cppm
 * @brief ISO directory traversal and search result collection.
 */

export module isocmd.search.backend.isoTraversal;

import std;
import isocmd.search.backend.searchObservers;

export {

	/// Shared case-insensitive ISO extension test for discovery, mounting and USB input.
	bool hasIsoExtension(const std::filesystem::path& path);

	/**
	 * @brief Recursively discovers ISO paths, appending under the supplied mutex.
	 *
	 * A negative maxDepth allows unlimited traversal. collectDetails enables
	 * regular-file counting and filesystem error notifications. Cancellation is
	 * observed regardless of collectDetails and is never reset by this function.
	 */
	void discoverIsoFiles(const std::filesystem::path& path,
		std::vector<std::string>& isoFiles,
		std::atomic<std::size_t>& totalFiles,
		std::mutex& traverseFilesMutex, int maxDepth, bool collectDetails,
		const SearchObservers& observers = {});

}
