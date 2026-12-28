// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file discovery.cpp
 * @brief Parallel image discovery and updates to per-format caches.
 */

module isocmd.backend.search.images.discovery;

import std;
import isocmd.backend.search.traversal;
import isocmd.backend.infra.cancellation;
import isocmd.backend.search.images.cache;
import isocmd.backend.search.reporting;
import isocmd.backend.threadpool.threadpool;
import isocmd.backend.threadpool.workerGroup;
import isocmd.backend.text.strings;
import isocmd.backend.converters.shared.imageFormat;

namespace fs = std::filesystem;

/** @brief Match a filename against the shared conversion keys and aliases. */
static bool matchesImageFormat(const fs::path& path, std::optional<ImageFormat> kind) {
	const auto suffix = filenameExtension(path.native());
	if (suffix.size() != 4) {
		return false;
	}
	char lower[3];
	for (std::size_t i = 0; i < 3; ++i) {
		const auto c = static_cast<unsigned char>(suffix[i + 1]);
		lower[i] = static_cast<char>(std::tolower(c));
	}
	const auto format = conversionFormat(std::string_view(lower, 3));
	return format && (!kind || *kind == *format);
}

/** @brief Run the same grouped image search for uncached batches and single-format cache updates. */
static void scanPathsParallel(std::vector<SearchGroup> groups,
	std::optional<ImageFormat> kind, int maxDepth,
	const SearchCallbacks& callbacks, std::atomic<std::size_t>& totalFiles,
	std::unordered_set<std::string>& discoveredImagePaths,
	const std::unordered_set<std::string>& extensions = {}) {
	// Only single-format searches use a cache snapshot. It outlives every submitted job.
	const auto cacheSet = kind ? imageCaches.lookupSnapshot(*kind) : std::unordered_set<std::string>{};
	const auto scan = [&](SearchGroup group) {
		std::unordered_set<std::string> matches;
		traverseSearchGroup(std::move(group), callbacks, totalFiles, [&](const fs::path& path) {
			if (!extensions.empty()) {
				const auto suffix = filenameExtension(path.native());
				if (suffix.size() != 4 || !std::ranges::any_of(extensions, [&](const auto& ext) {
					return matchesExtension(suffix.substr(1), ext);
				})) {
					return;
				}
			}
			if (matchesImageFormat(path, kind) && !cacheSet.contains(path.native())) {
				matches.insert(path.native());
			}
		}, maxDepth);
		return matches;
	};
	if (!kind && groups.size() == 1) {
		discoveredImagePaths.merge(scan(std::move(groups.front())));
	} else {
		auto& pool = getStaticThreadPool();
		WorkerGroup<std::unordered_set<std::string>> scans(pool, groups.size());
		for (auto& group : groups) {
			scans.submit([group = std::move(group), &scan]() mutable {
				return scan(std::move(group));
			});
		}
		scans.wait();
		scans.collect([&](auto result) { discoveredImagePaths.merge(result); });
	}
	if (callbacks.progress && !groups.empty()) {
		callbacks.progress(totalFiles.load());
	}
}

/** @brief Return uncached conversion candidates, discarding cancelled discoveries. */
std::unordered_set<std::string> discoverImageFiles(const std::vector<std::string>& inputPaths,
	int maxDepth, const SearchCallbacks& callbacks,
	const std::unordered_set<std::string>& extensions) {
	std::unordered_set<std::string> files;
	std::atomic<std::size_t> total{0};
	auto groups = groupSearchPaths(inputPaths);
	if (!groups.empty()) {
		scanPathsParallel(std::move(groups), std::nullopt, maxDepth, callbacks, total, files, extensions);
	}
	if (GlobalState::g_operationCancelled.load()) {
		files.clear();
	}
	return files;
}

/**
 * @brief Appends newly discovered paths without duplicating cached entries.
 */
static void updateImageSearchCache(ImageCacheEntry& entry,
	const std::unordered_set<std::string>& discoveredImagePaths) {
	if (discoveredImagePaths.empty()) {
		return;
	}

	auto& currentCache = entry.files;
	std::vector<std::string_view> newFiles;
	{
		std::unordered_set<std::string_view> currentCacheSet;
		currentCacheSet.reserve(currentCache.size());
		currentCacheSet.insert(currentCache.begin(), currentCache.end());
		for (const auto& fileName : discoveredImagePaths) {
			if (!currentCacheSet.contains(fileName)) {
				newFiles.push_back(fileName);
			}
		}
	}
	if (!newFiles.empty()) {
		entry.sortedNamesOnly.reset();
		currentCache.reserve(currentCache.size() + newFiles.size());
		for (auto file : newFiles) {
			currentCache.emplace_back(file);
		}
	}
}

/**
 * @brief Merge completed discoveries into the format cache and return its current entries.
 */
std::vector<std::string> discoverAndCacheImageFiles(const std::vector<std::string>& inputPaths,
	std::unordered_set<std::string>& discoveredImagePaths,
	int& previousCacheSize, ImageFormat kind,
	const SearchCallbacks& callbacks,
	std::atomic<std::size_t>& totalFiles) {
	auto& entry = imageCaches.entry(kind);
	{
		std::lock_guard lock(entry.mutex);
		previousCacheSize = entry.files.size();
	}

	auto groups = groupSearchPaths(inputPaths);
	if (groups.empty()) {
		std::lock_guard lock(entry.mutex);
		return entry.files;
	}

	scanPathsParallel(std::move(groups), kind, -1, callbacks, totalFiles, discoveredImagePaths);
	std::lock_guard lock(entry.mutex);
	// Do not commit discoveries from a cancelled scan.
	if (GlobalState::g_operationCancelled.load()) {
		discoveredImagePaths.clear();
	} else {
		updateImageSearchCache(entry, discoveredImagePaths);
	}

	return entry.files;
}
