// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.platform.posix;
import isocmd.core.cancellation;
import isocmd.core.globalMutexes;
import isocmd.core.imageCacheStore;
import isocmd.core.paths;
import isocmd.database.databaseOps;
import isocmd.input.terminalControl;
import isocmd.search.ui.search;
import isocmd.threadpool.threadpool;
import isocmd.ui.display.themes;
import isocmd.ui.info.verbose;
import isocmd.util.stringManipulation;

import isocmd.search.backend.imageSearchBackend;
namespace fs = std::filesystem;
void toLowerInPlace(std::string& str);

/**
 * @brief Checks whether a file matches the selected disc-image format.
 * @param entry Path whose extension is checked case-insensitively.
 * @param mode Active format flags, with BIN/IMG as the fallback.
 * @return True when the extension matches the selected category.
 */
static bool blacklist(const std::filesystem::path& entry, CacheMode mode) {

	std::string extLower = entry.extension().string();
	toLowerInPlace(extLower);

	if (mode.daa) return extLower == ".daa" || extLower == ".gbi";
	if (mode.mdf) return extLower == ".mdf";
	if (mode.nrg) return extLower == ".nrg";
	if (mode.uif) return extLower == ".uif";
	if (mode.b5i) return extLower == ".b5i" || extLower == ".bwi";
	if (mode.cdi) return extLower == ".cdi";
	if (mode.pdi) return extLower == ".pdi";
	return extLower == ".bin" || extLower == ".img";

}

/**
 * @brief Resolves the display label for the active disc-image filter mode.
 *
 * @param mode Format category ("bin", "img", "mdf", "nrg", "daa", "uif", "b5i", "cdi", or "pdi").
 * @return Uppercase format label used in progress and status messages.
 */
static std::string getModeLabel(const std::string& mode) {

	if (mode == "mdf") return "MDF";
	if (mode == "nrg") return "NRG";
	if (mode == "daa") return "DAA/GBI";
	if (mode == "uif") return "UIF";
	if (mode == "b5i") return "B5I/BWI";
	if (mode == "cdi") return "CDI";
	if (mode == "pdi") return "PDI";
	return "BIN/IMG";

}

/**
 * @brief Copies the active RAM cache for the given format mode into a lookup set.
 *
 * Acquires @c GlobalMutexes::globalSetsMutex while reading the corresponding
 * cache vector owned by @c ImageCacheStore.
 *
 * @param mode Format category ("bin", "img", "mdf", "nrg", "daa", "uif", "b5i", "cdi", or "pdi").
 * @return Set of previously cached file paths for fast lookup.
 */
static std::unordered_set<std::string> buildCacheLookupSet(const std::string& mode) {

	std::unordered_set<std::string> cacheSet;
	std::lock_guard<std::mutex> lock(GlobalMutexes::globalSetsMutex);

	const auto& cache = imageCaches.entry(ImageCacheStore::kindFor(mode).value_or(ImageCacheStore::Kind::binImg)).files;

	cacheSet.insert(cache.begin(), cache.end());
	return cacheSet;

}

/**
 * @brief Records a user-cancellation message once into the error set.
 *
 * Acquires @c GlobalMutexes::globalSetsMutex, clears prior entries on the
 * first cancellation notice, and appends a formatted cancellation message.
 *
 * @param mode                  Format category ("bin", "img", "mdf", "nrg",
 *                              or "daa").
 * @param dt                    Theme palette used for console formatting.
 * @param cancelledMessageAdded Atomic guard ensuring the message is added once.
 * @param processedErrorsFind   Destination set for status and error messages.
 */
static void recordCancellationNotice(const std::string& mode,
                                   const VerboseAndDatabaseTheme& dt,
                                   std::atomic<bool>& cancelledMessageAdded,
                                   std::unordered_set<std::string>& processedErrorsFind) {

	std::lock_guard<std::mutex> lock(GlobalMutexes::globalSetsMutex);

	if (!cancelledMessageAdded.exchange(true)) {
		processedErrorsFind.clear();
		processedErrorsFind.insert(dt.yellow + getModeLabel(mode) +
		                           " search interrupted by user\n\n" + dt.reset);
	}

}

/**
 * @brief Increments the shared file counter and prints progress every 100 files.
 *
 * @param totalFiles Shared atomic counter of regular files visited.
 */
static void updateProgressCounter(std::atomic<std::size_t>& totalFiles) {

	const std::uint64_t val = totalFiles.fetch_add(1, std::memory_order_relaxed) + 1;
	if (val % 100 == 0) {
		std::lock_guard<std::mutex> lock(GlobalMutexes::couNtMutex);
		std::cout << "\r" << color << "Total files processed: " << val << std::flush;
	}

}

/**
 * @brief Evaluates a matched directory entry and records it if newly discovered.
 *
 * Checks the entry against the preloaded cache set and local result set under
 * @c GlobalMutexes::globalSetsMutex, invoking @p callback when inserted.
 *
 * @param entry          Directory entry that passed the format filter.
 * @param cacheSet       Preloaded lookup set of previously cached paths.
 * @param localFileNames Set of newly discovered paths for this scan task.
 * @param callback       Callback invoked with file path and parent directory.
 */
static void tryRecordDiscoveredFile(const std::filesystem::directory_entry& entry,
                                    const std::unordered_set<std::string>& cacheSet,
                                    std::unordered_set<std::string>& localFileNames,
                                    const std::function<void(const std::string&, const std::string&)>& callback) {

	const std::string fileName = entry.path().string();

	std::lock_guard<std::mutex> lock(GlobalMutexes::globalSetsMutex);
	if (!cacheSet.contains(fileName) && localFileNames.insert(fileName).second) {
		callback(fileName, entry.path().parent_path().string());
	}

}

/**
 * @brief Scans one directory for newly discovered disc-image files.
 *
 * Recursively visits regular files, counts each one for progress reporting,
 * and applies the selected format and filename filters. The active RAM cache
 * is copied into a lookup set once per task; matching paths not already cached
 * are added to the result set and passed to @p callback. Filesystem errors
 * are added to @p processedErrorsFind.
 *
 * The global cancellation flag is observed but not reset here. The caller
 * resets it before launching the parallel scan.
 *
 * @param path                Directory to scan.
 * @param mode                Format category ("bin", "img", "mdf", "nrg",
 *                            or "daa").
 * @param callback            Invoked for each newly discovered file while
 *                            @c globalSetsMutex is held.
 * @param processedErrorsFind Receives traversal errors and cancellation
 *                            information.
 * @param totalFiles          Shared atomic count of regular files visited.
 * @return Newly discovered file paths from this directory.
 */
static std::unordered_set<std::string> processPaths(const std::string& path, const std::string& mode,
                                                    const std::function<void(const std::string&, const std::string&)>& callback,
                                                    std::unordered_set<std::string>& processedErrorsFind,
                                                    std::atomic<std::size_t>& totalFiles) {

	const VerboseAndDatabaseTheme dt = getDatabaseTheme();

	std::unordered_set<std::string> localFileNames;
	std::atomic<bool> g_CancelledMessageAdded{false};

	disableInput();

	try {
		const CacheMode cacheMode{
			.mdf = mode == "mdf", .nrg = mode == "nrg", .daa = mode == "daa",
			.uif = mode == "uif", .b5i = mode == "b5i", .cdi = mode == "cdi", .pdi = mode == "pdi"
		};

		const std::unordered_set<std::string> cacheSet = buildCacheLookupSet(mode);

		for (const auto& entry : std::filesystem::recursive_directory_iterator(path)) {
			if (GlobalState::g_operationCancelled.load()) {
				recordCancellationNotice(mode, dt, g_CancelledMessageAdded, processedErrorsFind);
				break;
			}

			if (!entry.is_regular_file()) {
				continue;
			}

			updateProgressCounter(totalFiles);

			if (blacklist(entry, cacheMode)) {
				tryRecordDiscoveredFile(entry, cacheSet, localFileNames, callback);
			}
		}
	} catch (const std::filesystem::filesystem_error& e) {
		std::lock_guard<std::mutex> lock(GlobalMutexes::globalSetsMutex);
		processedErrorsFind.insert(dt.red + "Error traversing path: " + path + " - " +
		                           e.what() + dt.reset);
	}

	return localFileNames;

}

/**
 * @brief Retrieves the corresponding global cache pointer and populates the previous cache size.
 *
 * @param mode            Format category ("bin"/"img", "mdf", "nrg", "daa", "uif", "b5i", "cdi", or "pdi").
 * @param currentCacheOld Receives the size of the cache prior to new additions.
 * @return Pointer to the matched format cache vector, or nullptr if unsupported.
 */
static std::vector<std::string>* getCacheForMode(const std::string& mode, int& currentCacheOld) {

	if (const auto kind = ImageCacheStore::kindFor(mode)) {
		auto& files = imageCaches.entry(*kind).files;
		currentCacheOld = files.size();
		return &files;
	}
	return nullptr;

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

/**
 * @brief Submits path scanning tasks to the static thread pool and collects results.
 *
 * Enqueues one task per filtered path, waits for every future, then merges each
 * task's discovered-file set into @p fileNames.
 *
 * @param filteredPaths       Optimized list of paths to scan.
 * @param mode                Format category being scanned.
 * @param callback            Optional file-discovery callback.
 * @param processedErrorsFind Scan error collection.
 * @param totalFiles          Atomic counter for total visited files.
 * @param fileNames           Output set receiving discovered file paths.
 */
static void scanPathsParallel(const std::vector<std::string>& filteredPaths,
                              const std::string& mode,
                              const std::function<void(const std::string&, const std::string&)>& callback,
                              std::unordered_set<std::string>& processedErrorsFind,
                              std::atomic<std::size_t>& totalFiles,
                              std::unordered_set<std::string>& fileNames) {

	auto& pool = getStaticThreadPool();
	std::vector<std::future<std::unordered_set<std::string>>> threadFutures;

	for (const auto& path : filteredPaths) {
		std::string pathCopy = path;
		threadFutures.push_back(pool.enqueue(
		    [path = std::move(pathCopy), &mode, &callback, &processedErrorsFind, &totalFiles]()
		        -> std::unordered_set<std::string> {

				return processPaths(path, mode, callback, processedErrorsFind, totalFiles);

			}));
	}

	for (auto& future : threadFutures) {
		if (future.valid()) {
			future.wait();
		}
	}

	for (auto& future : threadFutures) {
		if (future.valid()) {
			std::unordered_set<std::string> threadResult = future.get();
			fileNames.insert(threadResult.begin(), threadResult.end());
		}
	}

}

/**
 * @brief Merges newly discovered files into the cache, flushes input, and restores states.
 *
 * @param currentCache Target cache vector to update.
 * @param fileNames    Aggregated set of discovered files.
 */
static void updateCacheAndFinalize(std::vector<std::string>* currentCache,
                                  const std::unordered_set<std::string>& fileNames) {

	std::unordered_set<std::string> currentCacheSet(currentCache->begin(), currentCache->end());
	std::vector<std::string> newFiles;

	for (const auto& fileName : fileNames) {
		if (currentCacheSet.insert(fileName).second) {
			newFiles.push_back(fileName);
		}
	}

	if (!newFiles.empty()) {
		currentCache->insert(currentCache->end(), newFiles.begin(), newFiles.end());
	}

	flushStdin();
	restoreInput();

}

/**
 * @brief Scans multiple directories and merges discovered files into a RAM cache.
 *
 * Lexically normalizes and deduplicates the input paths, then removes paths
 * covered by an already selected parent directory. The remaining directories
 * are scanned in parallel. After all tasks finish, their results are
 * aggregated, deduplicated against the selected cache, and appended to it.
 *
 * The operation-cancellation flag is reset before tasks are submitted. All
 * tasks are joined before returning because they capture references to caller
 * data. Error sets and @p totalFiles remain populated for the caller's result
 * display and resize repaint handling.
 *
 * @param inputPaths          Directories to scan.
 * @param fileNames           Receives discovered file paths.
 * @param currentCacheOld     Receives the cache size before additions.
 * @param mode                Format category ("bin"/"img", "mdf", "nrg",
 *                            or "daa/gbi").
 * @param callback            Optional callback for each newly discovered file.
 * @param processedErrorsFind Receives scan errors and cancellation information.
 * @param totalFiles          Shared count of regular files visited by all tasks.
 * @return A copy of the updated cache for @p mode; an empty vector for an
 *         unsupported mode.
 */
std::vector<std::string> findFiles(const std::vector<std::string>& inputPaths,
                                   std::unordered_set<std::string>& fileNames,
                                   int& currentCacheOld, const std::string& mode,
                                   const std::function<void(const std::string&, const std::string&)>& callback,
                                   std::unordered_set<std::string>& processedErrorsFind,
                                   std::atomic<std::size_t>& totalFiles) {

	setupSignalHandlerCancellations();
	GlobalState::g_operationCancelled.store(false);
	disableInput();

	std::vector<std::string>* currentCache = getCacheForMode(mode, currentCacheOld);
	if (!currentCache) {
		restoreInput();
		return {};
	}

	std::vector<std::string> filteredPaths = normalizeAndFilterPaths(inputPaths);
	if (filteredPaths.empty()) {
		flushStdin();
		restoreInput();
		return *currentCache;
	}

	scanPathsParallel(filteredPaths, mode, callback, processedErrorsFind, totalFiles, fileNames);

	{
		std::lock_guard<std::mutex> lock(GlobalMutexes::couNtMutex);
		std::cout << "\r" << color << "Total files processed: " << totalFiles.load() << std::flush;
	}

	updateCacheAndFinalize(currentCache, fileNames);

	return *currentCache;

}
