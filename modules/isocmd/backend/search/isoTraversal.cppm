// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file isoTraversal.cppm
 * @brief ISO directory traversal and search result collection.
 */

export module isocmd.backend.search.isoTraversal;

import std;
import isocmd.backend.search.reporting;

export {
	/**
	 * @brief Recursively discovers ISO paths, appending under the supplied mutex.
	 *
	 * Matches found before a filesystem error are retained.
	 * A negative maxDepth allows unlimited traversal. collectDetails enables
	 * regular-file counting and filesystem error notifications. Cancellation is
	 * observed regardless of collectDetails and is never reset by this function.
	 */
	void discoverIsoFiles(const std::filesystem::path& path,
		std::vector<std::string>& isoFiles,
		std::atomic<std::size_t>& totalFiles,
		std::mutex& traverseFilesMutex, int maxDepth, bool collectDetails,
		const SearchCallbacks& callbacks = {});
}
