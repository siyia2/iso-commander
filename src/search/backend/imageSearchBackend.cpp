// SPDX-License-Identifier: GPL-3.0-or-later

module isocmd.search.backend.imageSearchBackend;

import std;
import isocmd.core.cancellation;
import isocmd.core.imageCacheStore;
import isocmd.search.backend.searchObservers;
import isocmd.threadpool.threadpool;
import isocmd.util.stringManipulation;

namespace fs = std::filesystem;

/** @brief Matches the selected format's extensions case-insensitively. */
static bool matchesImageFormat(const fs::path& entry, ImageCacheStore::Kind kind) {

	std::string extLower = entry.extension().string();
	toLowerInPlace(extLower);

	using Kind = ImageCacheStore::Kind;
	switch (kind) {
		case Kind::daaGbi: return extLower == ".daa" || extLower == ".gbi";
		case Kind::mdfMds: return extLower == ".mdf";
		case Kind::nrg: return extLower == ".nrg";
		case Kind::uif: return extLower == ".uif";
		case Kind::b5i: return extLower == ".b5i" || extLower == ".bwi";
		case Kind::cdi: return extLower == ".cdi";
		case Kind::pdi: return extLower == ".pdi";
		case Kind::binImg: return extLower == ".bin" || extLower == ".img";
	}
	return false;

}

/** @brief Scans one directory, reporting progress and raw diagnostic events. */
static std::unordered_set<std::string> scanImageDirectory(const std::string& path, ImageCacheStore::Kind kind,
                                                    const std::unordered_set<std::string>& cacheSet,
                                                    const SearchObservers& observers,
                                                    std::atomic<std::size_t>& totalFiles,
                                                    std::unordered_set<std::string>& pendingPaths) {

	std::unordered_set<std::string> coveredPaths;
	std::unordered_set<std::string> localFileNames;
	SearchFileCounter fileCounter(totalFiles, observers);

	try {
		for (const auto& entry : fs::recursive_directory_iterator(path)) {
			if (GlobalState::g_operationCancelled.load()) {
				fileCounter.flush();
				if (observers.cancelled) observers.cancelled();
				break;
			}

			// Only a real directory reached by this iterator can cover an explicit root.
			if (!pendingPaths.empty() &&
			    pendingPaths.contains(entry.path().native()) &&
			    fs::is_directory(entry.symlink_status())) {
				coveredPaths.insert(entry.path().native());
			}

			if (!entry.is_regular_file()) continue;

			fileCounter.recordFile();

			if (matchesImageFormat(entry.path(), kind)) {
				auto fileName = entry.path().string();
				if (!cacheSet.contains(fileName)) localFileNames.insert(std::move(fileName));
			}
		}
		// A failed traversal cannot establish coverage of any deferred root.
		if (!GlobalState::g_operationCancelled.load()) {
			for (const auto& covered : coveredPaths) pendingPaths.erase(covered);
		}
	} catch (const fs::filesystem_error& e) {
		fileCounter.flush();
		if (observers.error) observers.error(path, e.what());
	}
	fileCounter.flush();

	return localFileNames;

}

/** @brief Groups normalized roots with potentially redundant explicit descendants. */
struct ImageSearchGroup {
	std::string root;
	std::unordered_set<std::string> descendants;
};

static std::vector<ImageSearchGroup> groupSearchPaths(const std::vector<std::string>& inputPaths) {
	std::vector<std::string> paths;
	for (const auto& original : inputPaths) {
		auto path = fs::path(original).lexically_normal().string();
		if (path.size() > 1 && path.back() == '/') path.pop_back();
		paths.push_back(std::move(path));
	}
	std::sort(paths.begin(), paths.end());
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

/** @brief Scans a root, then explicitly scans descendants not proven covered. */
static std::unordered_set<std::string> scanImageGroup(ImageSearchGroup group,
    ImageCacheStore::Kind kind, const std::unordered_set<std::string>& cacheSet,
    const SearchObservers& observers, std::atomic<std::size_t>& totalFiles) {
	auto result = scanImageDirectory(group.root, kind, cacheSet, observers, totalFiles, group.descendants);
	std::vector<std::string> remaining(group.descendants.begin(), group.descendants.end());
	std::sort(remaining.begin(), remaining.end());
	for (const auto& path : remaining) {
		if (GlobalState::g_operationCancelled.load()) break;
		if (!group.descendants.erase(path)) continue;
		auto extra = scanImageDirectory(path, kind, cacheSet, observers, totalFiles, group.descendants);
		result.merge(extra);
	}
	return result;
}

/** @brief Shares one immutable cache snapshot and joins all directory tasks before merging results. */
static void scanPathsParallel(std::vector<ImageSearchGroup> groups,
                              ImageCacheStore::Kind kind,
                              const SearchObservers& observers,
                              std::atomic<std::size_t>& totalFiles,
                              std::unordered_set<std::string>& discoveredImagePaths) {

	// The snapshot outlives every task, including on partial submission failure.
	const auto cacheSet = imageCaches.lookupSnapshot(kind);
	auto& pool = getStaticThreadPool();
	std::vector<std::future<std::unordered_set<std::string>>> threadFutures;
	threadFutures.reserve(groups.size());

	try {
		for (auto& group : groups) {
			threadFutures.push_back(pool.enqueue(
			    [group = std::move(group), kind, &cacheSet, &observers, &totalFiles]() mutable {
				    return scanImageGroup(std::move(group), kind, cacheSet, observers, totalFiles);
			    }));
		}
	} catch (...) {
		for (auto& future : threadFutures) if (future.valid()) future.wait();
		throw;
	}

	for (auto& future : threadFutures) if (future.valid()) future.wait();

	for (auto& future : threadFutures) {
		if (future.valid()) {
			auto threadResult = future.get();
			discoveredImagePaths.merge(threadResult);
		}
	}

}

/** @brief Appends newly discovered paths without duplicating cached entries. */
static void updateImageSearchCache(std::vector<std::string>& currentCache,
                                   const std::unordered_set<std::string>& discoveredImagePaths) {

	std::unordered_set<std::string> currentCacheSet(currentCache.begin(), currentCache.end());
	std::vector<std::string> newFiles;

	for (const auto& fileName : discoveredImagePaths) {
		if (currentCacheSet.insert(fileName).second) newFiles.push_back(fileName);
	}

	if (!newFiles.empty()) currentCache.insert(currentCache.end(),
	    std::make_move_iterator(newFiles.begin()), std::make_move_iterator(newFiles.end()));

}

std::vector<std::string> discoverAndCacheImageFiles(const std::vector<std::string>& inputPaths,
                                   std::unordered_set<std::string>& discoveredImagePaths,
                                   int& previousCacheSize, ImageCacheStore::Kind kind,
                                   const SearchObservers& observers,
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

	scanPathsParallel(std::move(groups), kind, observers, totalFiles, discoveredImagePaths);
	if (observers.progress) observers.progress(totalFiles.load());
	std::lock_guard lock(entry.mutex);
	// Do not commit discoveries from a cancelled scan.
	if (GlobalState::g_operationCancelled.load()) {
		discoveredImagePaths.clear();
	} else {
		updateImageSearchCache(entry.files, discoveredImagePaths);
	}

	return entry.files;

}
