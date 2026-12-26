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

/**
 * @brief Matches the selected format's extensions case-insensitively.
 */
static bool matchesImageFormat(const fs::path& entry, ImageFormat kind) {
	const auto extension = filenameExtension(entry.native());

	using Kind = ImageFormat;
	switch (kind) {
		case Kind::Daa: return matchesExtension(extension, ".daa") || matchesExtension(extension, ".gbi");
		case Kind::Mdf: return matchesExtension(extension, ".mdf");
		case Kind::Nrg: return matchesExtension(extension, ".nrg");
		case Kind::Uif: return matchesExtension(extension, ".uif");
		case Kind::B5i: return matchesExtension(extension, ".b5i") || matchesExtension(extension, ".bwi");
		case Kind::Cdi: return matchesExtension(extension, ".cdi");
		case Kind::Pdi: return matchesExtension(extension, ".pdi");
		case Kind::Ccd: return matchesExtension(extension, ".bin") || matchesExtension(extension, ".img");
	}
	return false;
}

/**
 * @brief Shares one immutable cache snapshot and joins all directory tasks before merging results.
 */
static void scanPathsParallel(std::vector<SearchGroup> groups,
	ImageFormat kind,
	const SearchCallbacks& callbacks,
	std::atomic<std::size_t>& totalFiles,
	std::unordered_set<std::string>& discoveredImagePaths) {
	// The snapshot outlives every task, including on partial submission failure.
	const auto cacheSet = imageCaches.lookupSnapshot(kind);
	auto& pool = getStaticThreadPool();
	WorkerGroup<std::unordered_set<std::string>> scans(pool, groups.size());
	for (auto& group : groups) {
		scans.submit([group = std::move(group), kind, &cacheSet, &callbacks, &totalFiles]() mutable {
			std::unordered_set<std::string> matches;
			traverseSearchGroup(std::move(group), callbacks, totalFiles, [&](const fs::path& path) {
				if (matchesImageFormat(path, kind) && !cacheSet.contains(path.native())) {
					matches.insert(path.native());
				}
			});
			return matches;
		});
	}
	scans.wait();
	scans.collect([&](auto result) { discoveredImagePaths.merge(result); });
}

/**
 * @brief Appends newly discovered paths without duplicating cached entries.
 */
static void updateImageSearchCache(std::vector<std::string>& currentCache,
	const std::unordered_set<std::string>& discoveredImagePaths) {
	if (discoveredImagePaths.empty()) {
		return;
	}

	std::unordered_set<std::string> currentCacheSet(currentCache.begin(), currentCache.end());
	std::vector<std::string> newFiles;

	for (const auto& fileName : discoveredImagePaths) {
		if (currentCacheSet.insert(fileName).second) {
			newFiles.push_back(fileName);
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

	scanPathsParallel(std::move(groups), kind, callbacks, totalFiles, discoveredImagePaths);
	if (callbacks.progress) {
		callbacks.progress(totalFiles.load());
	}
	std::lock_guard lock(entry.mutex);
	// Do not commit discoveries from a cancelled scan.
	if (GlobalState::g_operationCancelled.load()) {
		discoveredImagePaths.clear();
	} else {
		updateImageSearchCache(entry.files, discoveredImagePaths);
	}

	return entry.files;
}
