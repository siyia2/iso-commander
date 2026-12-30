// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cache.cpp
 * @brief Storage and retrieval of cached image paths by format.
 */

module isocmd.backend.search.images.cache;

import std;
import isocmd.backend.converters.shared.imageFormat;

/**
 * @brief Own the snapshot paths so workers can read them after unlocking the cache.
 */
std::unordered_set<std::string> ImageCacheStore::lookupSnapshot(ImageFormat kind) {
	auto& cache = entry(kind);
	std::lock_guard lock(cache.mutex);
	std::unordered_set<std::string> snapshot;
	snapshot.reserve(cache.files.size());
	snapshot.insert(cache.files.begin(), cache.files.end());
	return snapshot;
}

/**
 * @brief Remove a cached path from the image store.
 */
void ImageCacheStore::erasePath(ImageFormat kind, const std::string& path) {
	auto& cache = entry(kind);
	std::lock_guard lock(cache.mutex);
	std::erase(cache.files, path);
}
