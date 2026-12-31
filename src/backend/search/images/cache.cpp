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
ImageCacheSnapshot ImageCacheStore::lookupSnapshot(ImageFormat kind) {
	auto& cache = entry(kind);
	std::lock_guard lock(cache.mutex);
	return ImageCacheSnapshot(cache.files);
}

/** @brief Copy bytes into stable storage before releasing the cache lock. */
ImageCacheSnapshot::ImageCacheSnapshot(const std::vector<std::string>& files) {
	paths_.reserve(files.size());
	std::pmr::polymorphic_allocator<char> allocator(&storage_);
	for (const auto& file : files) {
		auto* data = allocator.allocate(std::max<std::size_t>(1, file.size()));
		std::copy(file.begin(), file.end(), data);
		paths_.emplace(data, file.size());
	}
}

/**
 * @brief Remove a cached path from the image store.
 */
void ImageCacheStore::erasePath(ImageFormat kind, const std::string& path) {
	auto& cache = entry(kind);
	std::lock_guard lock(cache.mutex);
	std::erase(cache.files, path);
}
