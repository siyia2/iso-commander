// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.core.cancellation;
import isocmd.core.globalMutexes;
import isocmd.core.imageCacheStore;
import isocmd.search.backend.imageSearchBackend;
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

/** @brief Copies the selected RAM cache into a per-task lookup set. */
static std::unordered_set<std::string> buildCacheLookupSet(ImageCacheStore::Kind kind) {

	std::lock_guard<std::mutex> lock(GlobalMutexes::globalSetsMutex);
	const auto& cache = imageCaches.entry(kind).files;
	return {cache.begin(), cache.end()};

}

/** @brief Scans one directory, reporting progress and raw diagnostic events. */
static std::unordered_set<std::string> processPaths(const std::string& path, ImageCacheStore::Kind kind,
                                                    const SearchObservers& observers,
                                                    std::atomic<std::size_t>& totalFiles) {

	std::unordered_set<std::string> localFileNames;

	try {
		const auto cacheSet = buildCacheLookupSet(kind);
		for (const auto& entry : fs::recursive_directory_iterator(path)) {
			if (GlobalState::g_operationCancelled.load()) {
				if (observers.cancelled) observers.cancelled();
				break;
			}

			if (!entry.is_regular_file()) continue;

			const auto val = totalFiles.fetch_add(1, std::memory_order_relaxed) + 1;
			if (val % 100 == 0 && observers.progress) observers.progress(val);

			if (matchesImageFormat(entry.path(), kind)) {
				const auto fileName = entry.path().string();
				if (!cacheSet.contains(fileName)) localFileNames.insert(fileName);
			}
		}
	} catch (const fs::filesystem_error& e) {
		if (observers.error) observers.error(path, e.what());
	}

	return localFileNames;

}

/**
 * @brief Lexically normalizes, deduplicates, and filters nested input paths.
 *
 * @param inputPaths Raw list of directory paths to process.
 * @return Filtered vector of unique, non-redundant paths.
 */
static std::vector<std::string> normalizeAndFilterPaths(const std::vector<std::string>& inputPaths) {

	auto normalizePath = [](const std::string& p) {

		std::string n = fs::path(p).lexically_normal().string();
		if (n.size() > 1 && n.back() == '/')
		    n.pop_back();
		return n;

	};

	std::unordered_set<std::string> uniqueNormalizedPaths;
	std::vector<std::string> normalizedPaths;

	for (const auto& originalPath : inputPaths) {
		std::string norm = normalizePath(originalPath);
		if (uniqueNormalizedPaths.insert(norm).second) {
			normalizedPaths.push_back(norm);
		}
	}

	std::sort(normalizedPaths.begin(), normalizedPaths.end());

	std::vector<std::string> filteredPaths;
	for (const auto& p : normalizedPaths) {
		if (filteredPaths.empty() || !p.starts_with(filteredPaths.back() + "/")) {
			filteredPaths.push_back(p);
		}
	}
	return filteredPaths;

}

/** @brief Joins all directory tasks before merging their discovered paths. */
static void scanPathsParallel(const std::vector<std::string>& filteredPaths,
                              ImageCacheStore::Kind kind,
                              const SearchObservers& observers,
                              std::atomic<std::size_t>& totalFiles,
                              std::unordered_set<std::string>& fileNames) {

	auto& pool = getStaticThreadPool();
	std::vector<std::future<std::unordered_set<std::string>>> threadFutures;
	threadFutures.reserve(filteredPaths.size());

	try {
		for (const auto& path : filteredPaths) {
			threadFutures.push_back(pool.enqueue(
			    [path, kind, &observers, &totalFiles]() {
				    return processPaths(path, kind, observers, totalFiles);
			    }));
		}
	} catch (...) {
		for (auto& future : threadFutures) if (future.valid()) future.wait();
		throw;
	}

	for (auto& future : threadFutures) if (future.valid()) future.wait();

	for (auto& future : threadFutures) {
		if (future.valid()) {
			const auto threadResult = future.get();
			fileNames.insert(threadResult.begin(), threadResult.end());
		}
	}

}

/** @brief Appends newly discovered paths without duplicating cached entries. */
static void updateImageSearchCache(std::vector<std::string>& currentCache,
                                   const std::unordered_set<std::string>& fileNames) {

	std::unordered_set<std::string> currentCacheSet(currentCache.begin(), currentCache.end());
	std::vector<std::string> newFiles;

	for (const auto& fileName : fileNames) {
		if (currentCacheSet.insert(fileName).second) newFiles.push_back(fileName);
	}

	if (!newFiles.empty()) currentCache.insert(currentCache.end(), newFiles.begin(), newFiles.end());

}

std::vector<std::string> findFiles(const std::vector<std::string>& inputPaths,
                                   std::unordered_set<std::string>& fileNames,
                                   int& currentCacheOld, ImageCacheStore::Kind kind,
                                   const SearchObservers& observers,
                                   std::atomic<std::size_t>& totalFiles) {

	auto& currentCache = imageCaches.entry(kind).files;
	currentCacheOld = currentCache.size();

	const auto filteredPaths = normalizeAndFilterPaths(inputPaths);
	if (filteredPaths.empty()) return currentCache;

	scanPathsParallel(filteredPaths, kind, observers, totalFiles, fileNames);
	if (observers.progress) observers.progress(totalFiles.load());
	updateImageSearchCache(currentCache, fileNames);

	return currentCache;

}
