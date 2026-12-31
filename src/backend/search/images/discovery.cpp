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

/** @brief Normalize a three-byte conversion key once for both CLI filters and format lookup. */
std::optional<ImageFormat> classifyImagePath(std::string_view path,
	const std::unordered_set<std::string>* extensions, std::optional<ImageFormat> kind) {
	const auto suffix = filenameExtension(path);
	if (suffix.size() != 4) {
		return std::nullopt;
	}
	char key[3];
	for (std::size_t i = 0; i < sizeof(key); ++i) {
		key[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(suffix[i + 1])));
	}
	const std::string_view normalized(key, sizeof(key));
	if (extensions && !extensions->empty() && std::ranges::find(*extensions, normalized) == extensions->end()) {
		return std::nullopt;
	}
	if (kind) {
		const auto& info = imageInfo(*kind);
		return normalized == info.key || normalized == info.alias ? kind : std::nullopt;
	}
	return conversionFormat(normalized);
}

/** @brief Take the whole table when empty, otherwise merge unique nodes. */
void mergeImagePaths(std::unordered_set<std::string>& destination, std::unordered_set<std::string>&& found) {
	if (destination.empty()) {
		destination = std::move(found);
	} else {
		destination.merge(found);
	}
}

/** @brief Run the same grouped image search for uncached batches and single-format cache updates. */
static void scanPathsParallel(std::vector<SearchGroup> groups,
	std::optional<ImageFormat> kind, int maxDepth,
	const SearchCallbacks& callbacks, std::atomic<std::size_t>& totalFiles,
	std::unordered_set<std::string>& discoveredImagePaths,
	const std::unordered_set<std::string>& extensions = {}) {
	// Only single-format searches use a cache snapshot. It outlives every submitted job.
	const auto cacheSet = kind ? imageCaches.lookupSnapshot(*kind) : ImageCacheSnapshot{};
	const auto scan = [&](SearchGroup group) {
		std::unordered_set<std::string> matches;
		traverseSearchGroup(std::move(group), callbacks, totalFiles, [&](const fs::path& path) {
			if (classifyImagePath(path.native(), &extensions, kind) && !cacheSet.contains(path.native())) {
				matches.insert(path.native());
			}
		}, maxDepth);
		return matches;
	};
	if (!kind && groups.size() == 1) {
		mergeImagePaths(discoveredImagePaths, scan(std::move(groups.front())));
	} else {
		auto& pool = getStaticThreadPool();
		WorkerGroup<std::unordered_set<std::string>> scans(pool, groups.size());
		for (auto& group : groups) {
			scans.submit([group = std::move(group), &scan]() mutable {
				return scan(std::move(group));
			});
		}
		scans.wait();
		scans.collect([&](auto result) { mergeImagePaths(discoveredImagePaths, std::move(result)); });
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
static void updateImageSearchCache(std::vector<std::string>& currentCache,
	const std::unordered_set<std::string>& discoveredImagePaths) {
	if (discoveredImagePaths.empty()) {
		return;
	}

	std::vector<std::string> newFiles;
	{
		// Release borrowed keys before appending can relocate cache strings.
		std::pmr::monotonic_buffer_resource storage;
		std::pmr::unordered_set<std::string_view> cached{&storage};
		cached.reserve(currentCache.size());
		cached.insert(currentCache.begin(), currentCache.end());

		for (const auto& fileName : discoveredImagePaths) {
			if (!cached.contains(fileName)) {
				newFiles.push_back(fileName);
			}
		}
	}

	if (!newFiles.empty()) {
		currentCache.insert(currentCache.end(),
			std::make_move_iterator(newFiles.begin()), std::make_move_iterator(newFiles.end()));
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
		updateImageSearchCache(entry.files, discoveredImagePaths);
	}

	return entry.files;
}
