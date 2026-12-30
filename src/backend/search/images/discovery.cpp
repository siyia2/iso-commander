// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file discovery.cpp
 * @brief Parallel image discovery and updates to per-format caches.
 */

module isocmd.backend.search.images.discovery;

import std;
import isocmd.backend.converters.shared.descriptors;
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
	const std::unordered_set<std::string>* extensions, std::optional<ImageFormat> kind, bool descriptors) {
	const auto suffix = filenameExtension(path);
	if (suffix.size() != 4) {
		return std::nullopt;
	}
	char key[3];
	for (std::size_t i = 0; i < sizeof(key); ++i) {
		key[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(suffix[i + 1])));
	}
	std::string_view normalized(key, sizeof(key));
	if (descriptors) {
		const auto data = isocmd_descriptors::imageKey(normalized);
		if (!data.empty()) {
			normalized = data;
		}
	}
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

/** @brief Keep the legacy name for a single, automatically paired data file. */
static bool ordinaryPair(const std::string& table, const std::vector<std::string>& names) {
	if (names.size() != 1 || !classifyImagePath(names.front())) {
		return false;
	}
	const fs::path path(table);
	const auto ext = path.extension().string();
	const auto lower = [](unsigned char ch) { return std::islower(ch); };
	const auto upper = [](unsigned char ch) { return std::isupper(ch); };
	return fs::path(names.front()).stem() == path.stem() &&
		(!std::ranges::any_of(ext, lower) || !std::ranges::any_of(ext, upper));
}

/** @brief Use one descriptor job for each split set and retain ordinary single-image names. */
static void groupSets(std::unordered_set<std::string>& files, const std::set<std::string>& tables,
	bool scan, ImageMemberGroups* selectedMembers = nullptr) {
	for (const auto& table : tables) {
		if (GlobalState::g_operationCancelled.load()) {
			return;
		}
		const auto names = isocmd_descriptors::members(table);
		if (names.empty()) {
			continue;
		}
		const bool selected = files.contains(table);
		if (!selected && ordinaryPair(table, names) && files.contains(names.front())) {
			continue;
		}
		bool matched = selected;
		for (const auto& path : names) {
			if (files.erase(path)) {
				matched = true;
				if (selectedMembers) {
					(*selectedMembers)[table].push_back(path);
				}
			}
		}
		if (matched || scan) {
			files.insert(table);
		}
	}
}

/** @brief Inspect each explicit operand directory once for differently named track tables. */
void groupImageOperands(std::unordered_set<std::string>& files, std::optional<ImageFormat> kind,
	ImageMemberGroups* selectedMembers) {
	std::set<std::string> tables;
	std::set<fs::path> parents;
	for (const auto& file : files) {
		const auto format = kind ? kind : classifyImagePath(file, nullptr, {}, true);
		if (format == ImageFormat::Ccd || format == ImageFormat::Mdf || format == ImageFormat::B5i) {
			parents.insert(fs::path(file).parent_path());
		}
	}
	for (const auto& parent : parents) {
		std::error_code ec;
		for (fs::directory_iterator it(parent, ec), end; !ec && it != end; it.increment(ec)) {
			if (GlobalState::g_operationCancelled.load()) {
				return;
			}
			const auto& path = it->path().native();
			if (!classifyImagePath(path) && classifyImagePath(path, nullptr, kind, true)) {
				tables.insert(path);
			}
		}
	}
	groupSets(files, tables, false, selectedMembers);
}

/** @brief Expose numbered physical parts only when a descriptor identifies them. */
static void addNumberedMembers(std::unordered_set<std::string>& files, const std::set<std::string>& tables) {
	for (const auto& table : tables) {
		if (GlobalState::g_operationCancelled.load()) {
			return;
		}
		for (const auto& path : isocmd_descriptors::members(table)) {
			std::error_code ec;
			if (!classifyImagePath(path) && fs::is_regular_file(fs::symlink_status(path, ec))) {
				files.insert(path);
			}
		}
	}
}

/** @brief Search for CLI jobs or physical members of the interactive cache. */
static void scanPathsParallel(std::vector<SearchGroup> groups,
	std::optional<ImageFormat> kind, int maxDepth,
	const SearchCallbacks& callbacks, std::atomic<std::size_t>& totalFiles,
	std::unordered_set<std::string>& discoveredImagePaths,
	const std::unordered_set<std::string>& extensions = {}) {
	// Only single-format searches use a cache snapshot. It outlives every submitted job.
	const auto cacheSet = kind ? imageCaches.lookupSnapshot(*kind) : std::unordered_set<std::string>{};
	std::set<std::string> tables;
	std::mutex mutex;
	const auto scan = [&](SearchGroup group) {
		std::unordered_set<std::string> matches;
		traverseSearchGroup(std::move(group), callbacks, totalFiles, [&](const fs::path& path) {
			if (!classifyImagePath(path.native(), &extensions, kind, true)) {
				return;
			}
			if (!classifyImagePath(path.native())) {
				std::lock_guard lock(mutex);
				tables.insert(path.native());
			} else if (!cacheSet.contains(path.native())) {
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
	if (!kind) {
		groupSets(discoveredImagePaths, tables, true);
	} else if (!tables.empty()) {
		addNumberedMembers(discoveredImagePaths, tables);
		std::erase_if(discoveredImagePaths, [&](const auto& path) { return cacheSet.contains(path); });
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
		std::unordered_set<std::string_view> cached;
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
