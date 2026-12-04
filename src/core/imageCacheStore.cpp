// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.core.imageCacheStore;

// Keep iterator-heavy algorithms out of the exported module interface.
std::unordered_set<std::string> ImageCacheStore::lookupSnapshot(Kind kind) {
	auto& cache = entry(kind);
	std::lock_guard lock(cache.mutex);
	return {cache.files.begin(), cache.files.end()};
}

void ImageCacheStore::erasePath(Kind kind, const std::string& path) {
	auto& cache = entry(kind);
	std::lock_guard lock(cache.mutex);
	std::erase(cache.files, path);
}
