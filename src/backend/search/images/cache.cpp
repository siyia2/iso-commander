// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cache.cpp
 * @brief Storage and retrieval of cached image paths by format.
 */

module isocmd.backend.search.images.cache;

import std;
import isocmd.backend.converters.shared.imageFormat;

/**
 * Keep iterator-heavy algorithms out of the exported module interface.
 */
/**
 * @brief Copy the cached paths into a lookup set for concurrent discovery.
 */
std::unordered_set<std::string> ImageCacheStore::lookupSnapshot(ImageFormat kind) {
	auto& cache = entry(kind);
	std::lock_guard lock(cache.mutex);
	return {cache.files.begin(), cache.files.end()};
}

/**
 * @brief Remove a cached path from the image store.
 */
void ImageCacheStore::erasePath(ImageFormat kind, const std::string& path) {
	auto& cache = entry(kind);
	std::lock_guard lock(cache.mutex);
	std::erase(cache.files, path);
}
