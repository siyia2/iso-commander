// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.search.backend.imageSearchBackend;

import std;
import isocmd.core.imageCacheStore;
import isocmd.search.backend.searchObservers;

export extern "C++" {

/**
 * @brief Scans paths in parallel and returns the selected cache after merging.
 *
 * The caller owns cancellation setup/reset and terminal state. All workers
 * share one immutable cache snapshot taken before task submission and finish
 * before return. discoveredImagePaths receives newly discovered paths;
 * if cancellation is requested before the cache merge, these paths are discarded
 * and the existing cache is returned unchanged. previousCacheSize records the
 * previous cache size. Progress is reported every
 * 100 regular files and once at the end of a nonempty scan.
 */
std::vector<std::string> discoverAndCacheImageFiles(const std::vector<std::string>& inputPaths,
                                   std::unordered_set<std::string>& discoveredImagePaths,
                                   int& previousCacheSize, ImageCacheStore::Kind kind,
                                   const SearchObservers& observers,
                                   std::atomic<std::size_t>& totalFiles);

} // extern "C++"
