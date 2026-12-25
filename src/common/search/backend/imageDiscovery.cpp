// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file imageDiscovery.cpp
 * @brief Parallel image discovery and updates to per-format caches.
 */

module isocmd.common.search.backend.imageDiscovery;

import std;
import isocmd.common.util.sort;
import isocmd.common.infra.cancellation;
import isocmd.common.search.backend.imageCacheStore;
import isocmd.common.search.backend.reporting;
import isocmd.common.threadpool.threadpool;
import isocmd.common.threadpool.workerGroup;
import isocmd.common.util.stringManipulation;
import isocmd.common.converters.shared.imageFormat;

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
 * @brief Scans one directory, reporting progress and raw diagnostic events.
 */
static std::unordered_set<std::string> scanImageDirectory(const std::string& path, ImageFormat kind,
	const std::unordered_set<std::string>& cacheSet,
	const SearchCallbacks& callbacks,
	std::atomic<std::size_t>& totalFiles,
	std::unordered_set<std::string>& pendingPaths) {
	std::unordered_set<std::string> coveredPaths;
	std::unordered_set<std::string> localFileNames;
	SearchFileCounter fileCounter(totalFiles, callbacks);

	try {
		for (const auto& entry : fs::recursive_directory_iterator(path)) {
			if (GlobalState::g_operationCancelled.load()) {
				fileCounter.flush();
				if (callbacks.cancelled) {
					callbacks.cancelled();
				}
				break;
			}

			// Only a real directory reached by this iterator can cover an explicit root.
			if (!pendingPaths.empty() &&
				pendingPaths.contains(entry.path().native()) &&
				fs::is_directory(entry.symlink_status())) {
				coveredPaths.insert(entry.path().native());
			}

			if (!entry.is_regular_file()) {
				continue;
			}

			fileCounter.recordFile();

			if (matchesImageFormat(entry.path(), kind)) {
				auto fileName = entry.path().string();
				if (!cacheSet.contains(fileName)) {
					localFileNames.insert(std::move(fileName));
				}
			}
		}
		// A failed traversal cannot establish coverage of any deferred root.
		if (!GlobalState::g_operationCancelled.load()) {
			for (const auto& covered : coveredPaths) {
				pendingPaths.erase(covered);
			}
		}
	} catch (const fs::filesystem_error& e) {
		fileCounter.flush();
		if (callbacks.error) {
			callbacks.error(path, e.what());
		}
	}
	fileCounter.flush();

	return localFileNames;
}

/**
 * @brief Groups normalized roots with potentially redundant explicit descendants.
 */
struct ImageSearchGroup {
	std::string root;
	std::unordered_set<std::string> descendants;
};

/**
 * @brief Group search roots with descendants that still require explicit coverage checks.
 */
static std::vector<ImageSearchGroup> groupSearchPaths(const std::vector<std::string>& inputPaths) {
	std::vector<std::string> paths;
	for (const auto& original : inputPaths) {
		auto path = fs::path(original).lexically_normal().string();
		if (path.size() > 1 && path.back() == '/') {
			path.pop_back();
		}
		paths.push_back(std::move(path));
	}
	sortStringsLexically(paths);
	paths.erase(std::unique(paths.begin(), paths.end()), paths.end());

	std::vector<ImageSearchGroup> groups;
	std::unordered_map<std::string, std::size_t> roots;
	for (const auto& path : paths) {
		auto slash = path.rfind('/');
		bool grouped = false;
		// Preserve legacy path spelling: neither '.' nor '/' implicitly covers
		// differently spelled relative or absolute input roots.
		while (slash != std::string::npos && slash != 0) {
			if (auto it = roots.find(path.substr(0, slash)); it != roots.end()) {
				groups[it->second].descendants.insert(path);
				grouped = true;
				break;
			}
			slash = path.rfind('/', slash - 1);
		}
		if (!grouped) {
			roots.emplace(path, groups.size());
			groups.push_back({path, {}});
		}
	}
	return groups;
}

/**
 * @brief Scans a root, then explicitly scans descendants not proven covered.
 */
static std::unordered_set<std::string> scanImageGroup(ImageSearchGroup group,
	ImageFormat kind, const std::unordered_set<std::string>& cacheSet,
	const SearchCallbacks& callbacks, std::atomic<std::size_t>& totalFiles) {
	auto result = scanImageDirectory(group.root, kind, cacheSet, callbacks, totalFiles, group.descendants);
	std::vector<std::string> remaining(group.descendants.begin(), group.descendants.end());
	sortStringsLexically(remaining);
	for (const auto& path : remaining) {
		if (GlobalState::g_operationCancelled.load()) {
			break;
		}
		if (!group.descendants.erase(path)) {
			continue;
		}
		auto extra = scanImageDirectory(path, kind, cacheSet, callbacks, totalFiles, group.descendants);
		result.merge(extra);
	}
	return result;
}

/**
 * @brief Shares one immutable cache snapshot and joins all directory tasks before merging results.
 */
static void scanPathsParallel(std::vector<ImageSearchGroup> groups,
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
			return scanImageGroup(std::move(group), kind, cacheSet, callbacks, totalFiles);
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
