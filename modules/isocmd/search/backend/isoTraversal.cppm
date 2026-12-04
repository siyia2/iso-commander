// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.search.backend.isoTraversal;

import std;
import isocmd.search.backend.searchObservers;

export extern "C++" {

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

} // extern "C++"
