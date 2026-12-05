// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.core.cancellation;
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

/** @brief Scans one directory, reporting progress and raw diagnostic events. */
static std::unordered_set<std::string> scanImageDirectory(const std::string& path, ImageCacheStore::Kind kind,
                                                    const std::unordered_set<std::string>& cacheSet,
                                                    const SearchObservers& observers,
                                                    std::atomic<std::size_t>& totalFiles) {

	std::unordered_set<std::string> localFileNames;
	SearchFileCounter fileCounter(totalFiles, observers);

	try {
		for (const auto& entry : fs::recursive_directory_iterator(path)) {
			if (GlobalState::g_operationCancelled.load()) {
				fileCounter.flush();
				if (observers.cancelled) observers.cancelled();
				break;
			}

			if (!entry.is_regular_file()) continue;

			fileCounter.recordFile();

			if (matchesImageFormat(entry.path(), kind)) {
				auto fileName = entry.path().string();
				if (!cacheSet.contains(fileName)) localFileNames.insert(std::move(fileName));
			}
		}
	} catch (const fs::filesystem_error& e) {
		fileCounter.flush();
		if (observers.error) observers.error(path, e.what());
	}
	fileCounter.flush();

	return localFileNames;

}

/** @brief Checks every lexical ancestor against the normalized input set. */
static bool hasInputAncestor(const std::string& path, const std::unordered_set<std::string>& inputPaths) {

	fs::path current(path);
	while (current.has_relative_path()) {
		// Leading parent references move upward, not into a descendant.
		if (current.filename() == ".." || current == ".") return false;
		auto parent = current.parent_path();
		if (parent.empty()) return inputPaths.contains(".");
		if (inputPaths.contains(parent.string())) return true;
		current = std::move(parent);
	}
	return false;

}

/**
 * @brief Lexically normalizes, deduplicates, and filters nested input paths.
 *
 * @param inputPaths Raw list of directory paths to process.
 * @return Filtered vector of unique, non-redundant paths.
 */
static std::vector<std::string> normalizeAndFilterPaths(const std::vector<std::string>& inputPaths) {

	auto normalizePath = [](const std::string& p) {

		const auto normalized = fs::path(p).lexically_normal();
		if (normalized.has_root_directory() && normalized.relative_path().empty())
		    return normalized.root_path().string();
		std::string n = normalized.string();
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
	for (auto& p : normalizedPaths) {
		if (!hasInputAncestor(p, uniqueNormalizedPaths)) {
			filteredPaths.push_back(std::move(p));
		}
	}
	return filteredPaths;

}

/** @brief Shares one immutable cache snapshot and joins all directory tasks before merging results. */
static void scanPathsParallel(const std::vector<std::string>& filteredPaths,
                              ImageCacheStore::Kind kind,
                              const SearchObservers& observers,
                              std::atomic<std::size_t>& totalFiles,
                              std::unordered_set<std::string>& discoveredImagePaths) {

	// The snapshot outlives every task, including on partial submission failure.
	const auto cacheSet = imageCaches.lookupSnapshot(kind);
	auto& pool = getStaticThreadPool();
	std::vector<std::future<std::unordered_set<std::string>>> threadFutures;
	threadFutures.reserve(filteredPaths.size());

	try {
		for (const auto& path : filteredPaths) {
			threadFutures.push_back(pool.enqueue(
			    [path, kind, &cacheSet, &observers, &totalFiles]() {
				    return scanImageDirectory(path, kind, cacheSet, observers, totalFiles);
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

	const auto filteredPaths = normalizeAndFilterPaths(inputPaths);
	if (filteredPaths.empty()) {
		std::lock_guard lock(entry.mutex);
		return entry.files;
	}

	scanPathsParallel(filteredPaths, kind, observers, totalFiles, discoveredImagePaths);
	if (observers.progress) observers.progress(totalFiles.load());
	std::lock_guard lock(entry.mutex);
	updateImageSearchCache(entry.files, discoveredImagePaths);

	return entry.files;

}
