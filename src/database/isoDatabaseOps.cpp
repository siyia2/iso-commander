// SPDX-License-Identifier: GPL-3.0-or-later

// Maintains the persistent ISO database: scan, add, load and remove missing paths.

import std;
import isocmd.platform.posix;
import isocmd.core.caches;
import isocmd.core.globalMutexes;
import isocmd.core.imageCacheStore;
import isocmd.core.lists;
import isocmd.core.paths;
import isocmd.core.threadCaps;
import isocmd.database.listState;
import isocmd.input.history;
import isocmd.input.terminalControl;
import isocmd.threadpool.threadpool;
import isocmd.ui.interface.pausePrompts;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.display.themes;

namespace GlobalState {
	std::vector<std::string> globalIsoFileList;

	extern const std::string databaseDirectory = std::string(std::getenv("HOME") ? std::getenv("HOME") : "").append("/.local/share/isocmd/database/");
	extern const std::string databaseFilename  = "iso_commander_database.txt";
	extern const std::string databaseFilePath  = std::string(databaseDirectory).append(databaseFilename);
	extern const std::string historyFilePath   = std::string(databaseDirectory).append("iso_commander_path_database.txt");
	extern const std::string filterHistoryFilePath = std::string(databaseDirectory).append("iso_commander_filter_database.txt");
	extern const std::string configDirectory = std::string(std::getenv("HOME") ? std::getenv("HOME") : "").append("/.config/isocmd/");
	extern const std::string configPath = std::string(configDirectory).append("config");
}

bool isValidDirectory(const std::string& path) {

	return std::filesystem::is_directory(path);

}

// Local ISO Database mutex
namespace {
	std::mutex dbFileMutex;
}

/**
 * @brief Checks the existence of cached database paths in parallel using the static thread pool.
 *
 * Divides the workload into chunks across available worker threads (up to
 * GlobalThreadCaps::CLEAN_THREAD_CAP) and checks each path using non-blocking file access checks.
 *
 * @param[in]  cache       Vector containing all path strings read from the database.
 * @param[out] pathExists  Reference to a vector of integers set to 1 if a path exists, or 0 if missing.
 * @return size_t          The total count of surviving (existing) paths found.
 */
static std::size_t checkPathsParallel(
    const std::vector<std::string>& cache,
    std::vector<int>& pathExists
) {

	ThreadPool& pool = getStaticThreadPool();
	std::atomic<std::size_t> existingCount{0};

	const std::size_t numThread = std::min({
		pool.threadCount(),
		static_cast<std::size_t>(GlobalThreadCaps::CLEAN_THREAD_CAP),
		cache.size()
	});

	if (numThread == 0) return 0;

	const std::size_t chunkSize = (cache.size() + numThread - 1) / numThread;
	std::vector<std::future<void>> futures;
	futures.reserve(numThread);

	for (std::size_t i = 0; i < numThread; ++i) {
		const std::size_t start = i * chunkSize;
		const std::size_t end   = std::min(cache.size(), start + chunkSize);

		if (start >= end) break;

		futures.emplace_back(
		    pool.enqueue([&cache, &pathExists, &existingCount, start, end] {

				for (std::size_t j = start; j < end; ++j) {
					if (posix::access(cache[j].c_str(), posix::kF_OK) == 0) {
						pathExists[j] = 1;
						existingCount.fetch_add(1, std::memory_order_relaxed);
					}
				}

			})
		);
	}

	for (auto& future : futures) {
		future.get();
	}

	return existingCount.load();

}

/**
 * @brief Keeps the newest complete entries within the serialized database byte limit.
 * @return Serialized size, including one newline per retained path.
 */
static std::size_t trimCacheToByteLimit(std::vector<std::string>& cache) {

	std::size_t remaining = GlobalState::maxDatabaseSize;
	auto first = cache.end();
	while (first != cache.begin()) {
		const auto previous = std::prev(first);
		if (previous->size() >= remaining) break;
		remaining -= previous->size() + 1;
		first = previous;
	}

	cache.erase(cache.begin(), first);
	return GlobalState::maxDatabaseSize - remaining;

}

/**
 * @brief Filters surviving entries, serializes them, and atomically replaces the database file.
 *
 * Trims surviving paths to the serialized byte limit, then writes them to a secure
 * temporary file using mkstemp, sets permissions (0644),
 * flushes buffers using fsync, and performs an atomic rename over the target database file
 * to guarantee read consistency.
 *
 * @param[in]  dbPath         File system path to the target database file.
 * @param[in,out] cache       Full list of paths originally loaded from the database.
 *                            Surviving entries are moved out of it, so its contents
 *                            are unspecified on return.
 * @param[in]  pathExists     Vector flags denoting which cache items survived.
 * @param[in]  survivingCount Number of set flags in pathExists (used to reserve).
 * @param[out] retained       Surviving path entries retained within the byte limit.
 * @return true               If the temp file creation, writing, syncing, and atomic rename succeed.
 * @return false              If any I/O, permissions, or system call fails.
 */
static bool writeAndRenameDatabase(
    const std::string& dbPath,
    std::vector<std::string>& cache,
    const std::vector<int>& pathExists,
    std::size_t survivingCount,
    std::vector<std::string>& retained
) {

	retained.clear();
	retained.reserve(survivingCount);

	for (std::size_t i = 0; i < cache.size(); ++i) {
		if (pathExists[i]) {
			retained.push_back(std::move(cache[i]));
		}
	}

	std::string buf;
	buf.reserve(trimCacheToByteLimit(retained));

	for (const auto& path : retained) {
		buf += path;
		buf += '\n';
	}

	std::string tmpPath =
	    (std::filesystem::path(dbPath).parent_path() /
	     "iso_commander_database_saved_XXXXXX").string();

	int tmpFd = posix::mkstemp(tmpPath.data());
	if (tmpFd == -1) return false;

	auto cleanupTmp = [&]() {

		posix::close(tmpFd);
		posix::unlink(tmpPath.c_str());

	};

	if (posix::fchmod(tmpFd, 0644) == -1) {
		cleanupTmp();
		return false;
	}

	if (posix::write(tmpFd, buf.data(), buf.size()) !=
	    static_cast<posix::ssize_t>(buf.size())) {
		cleanupTmp();
		return false;
	}

	if (posix::fsync(tmpFd) == -1) {
		cleanupTmp();
		return false;
	}

	posix::close(tmpFd);

	if (std::rename(tmpPath.c_str(), dbPath.c_str()) == -1) {
		posix::unlink(tmpPath.c_str());
		return false;
	}

	return true;

}

/**
 * @brief Removes non-existent ISO paths from the persistent database and the in-memory cache.
 *
 * Acquires dbFileMutex, opens the database with O_RDONLY, and applies a shared file lock (LOCK_SH).
 * - If the database file is missing (ENOENT), clears globalIsoFileList under
 *   GlobalMutexes::updateListMutex and returns.
 * - Reads all valid lines, validates path existence in parallel via the static thread pool, and if
 *   any paths are missing, atomically replaces the database file.
 * - Sets GlobalState::isoListDirty to true upon a successful rewrite and updates
 *   globalIsoFileList under lock if any entries were removed.
 *
 * Early returns (due to lock failure, empty cache, all paths surviving, or system call failures)
 * leave both the database file and the in-memory cache completely untouched.
 *
 * @param[out] globalIsoFileList Reference to the in-memory list of ISO files to update if changes occur.
 */
void removeNonExistentPathsFromDatabase(
    std::vector<std::string>& globalIsoFileList
) {

	std::vector<std::string> retained;
	bool anyRemoved = false;

	{
		std::lock_guard<std::mutex> fileLock(dbFileMutex);

		int fd = posix::open(GlobalState::databaseFilePath.c_str(), posix::kO_RDONLY);

		if (fd == -1) {
			if (posix::error() == posix::kENOENT) {
				std::lock_guard<std::mutex> lock(GlobalMutexes::updateListMutex);
				globalIsoFileList.clear();
			}
			return;
		}

		struct FdGuard {
			int fd;

			~FdGuard() {

				if (fd != -1) {
					posix::flock(fd, posix::kLOCK_UN);
					posix::close(fd);
				}

			}

			void release() {

				fd = -1;

			}
		} fdGuard{fd};

		if (posix::flock(fd, posix::kLOCK_SH) == -1) return;

		int dupFd = posix::dup(fd);
		if (dupFd == -1) return;

		std::FILE* file = posix::fdopen(dupFd, "r");

		if (!file) {
			posix::close(dupFd);
			return;
		}

		std::vector<std::string> cache;
		char* linePtr = nullptr;
		std::size_t len = 0;

		while (posix::getline(&linePtr, &len, file) != -1) {
			std::string line(linePtr);

			if (!line.empty() && line.back() == '\n') {
				line.pop_back();
			}

			if (!line.empty()) {
				cache.push_back(std::move(line));
			}
		}

		std::free(linePtr);
		std::fclose(file);

		fdGuard.release();
		posix::flock(fd, posix::kLOCK_UN);
		posix::close(fd);

		if (cache.empty()) return;

		std::vector<int> pathExists(cache.size(), 0);
		std::size_t existingCount = checkPathsParallel(cache, pathExists);

		if (existingCount == cache.size()) return;

		if (!writeAndRenameDatabase(
		        GlobalState::databaseFilePath,
		        cache,
		        pathExists,
		        existingCount,
		        retained
		    )) {
			return;
		}

		anyRemoved = true;
		GlobalState::isoListDirty.store(true);
	}

	if (anyRemoved) {
		std::lock_guard<std::mutex> lock(GlobalMutexes::updateListMutex);
		globalIsoFileList = std::move(retained);
	}

}

/**
 * @brief Counts non-empty lines in a file.
 *
 * A line is considered non-empty if it contains at least one character other
 * than space, tab, newline, carriage return, form feed, or vertical tab.
 *
 * @param filePath Path to the file to analyze.
 * @return Number of non-empty lines, or -1 if the file cannot be opened.
 */
static int countNonEmptyLines(const std::string& filePath) {

	std::ifstream file(filePath);

	if (!file.is_open()) {
		std::cerr << "Unable to open file: " << filePath << std::endl;
		return -1;
	}

	int nonEmptyLineCount = 0;
	std::string line;

	while (std::getline(file, line)) {
		if (!line.empty() &&
		    line.find_first_not_of(" \t\n\r\f\v") != std::string::npos) {
			++nonEmptyLineCount;
		}
	}

	file.close();
	return nonEmptyLineCount;

}

namespace {

	/**
	 * @brief Ensures the database directory exists and is a valid directory.
	 *
	 * @param dir Const reference to the filesystem path of the database directory.
	 * @return true if the directory exists and is valid, or was successfully created.
	 * @return false if creation failed or the path exists but is not a directory.
	 */
	bool ensureDatabaseDirectory(const std::filesystem::path& dir) {

		if (!std::filesystem::exists(dir) &&
		    !std::filesystem::create_directories(dir)) {
			return false;
		}

		return std::filesystem::is_directory(dir);

	}

	/**
	 * @brief Reads and parses existing ISO entries from the database file.
	 *
	 * Opens the database file in read-only mode, acquires a shared file lock (flock),
	 * and reads all lines into a vector of strings, stripping any carriage return characters.
	 *
	 * @param cachePath Const reference to the full filesystem path of the database file.
	 * @return Cached ISO paths, or an empty vector if the file doesn't exist or is empty.
	 */
	std::vector<std::string> readExistingCache(
	    const std::filesystem::path& cachePath
	) {

		std::vector<std::string> cache;

		int fd = posix::open(cachePath.c_str(), posix::kO_RDONLY);
		if (fd == -1) return cache;

		if (posix::flock(fd, posix::kLOCK_SH) == 0) {
			posix::Stat fileStat;

			if (posix::fstat(fd, &fileStat) == 0 && fileStat.st_size > 0) {
				std::vector<char> buffer(fileStat.st_size);

				posix::ssize_t bytesRead = posix::read(fd, buffer.data(), fileStat.st_size);

				if (bytesRead > 0 && bytesRead <= fileStat.st_size) {
					const char* start = buffer.data();
					const char* end = buffer.data() + bytesRead;

					while (start < end) {
						const auto* newline = static_cast<const char*>(std::memchr(start, '\n', end - start));
						const char* lineEnd = newline ? newline : end;
						std::string line(start, lineEnd);

						if (!line.empty() && line.back() == '\r') {
							line.pop_back();
						}

						if (!line.empty()) {
							cache.push_back(std::move(line));
						}

						start = (lineEnd < end) ? lineEnd + 1 : end;
					}
				}
			}

			posix::flock(fd, posix::kLOCK_UN);
		}

		posix::close(fd);
		return cache;

	}

	/**
	 * @brief Atomically replaces the database cache using a temporary file and rename.
	 *
	 * Trims the cache to GlobalState::maxDatabaseSize bytes if necessary, serializes entries
	 * with newline separators, and writes them to a uniquely created temporary file
	 * in the destination directory using mkstemp with permissions 0644.
	 *
	 * Handles partial writes and EINTR, synchronizes the temporary file with fsync,
	 * checks close errors, and atomically replaces the destination using rename.
	 * Finally, synchronizes the parent directory to improve crash durability.
	 *
	 * @param cachePath Const reference to the destination cache file path.
	 * @param cache Reference to the cache strings to be written and trimmed.
	 * @return true if the replacement and parent-directory synchronization succeed.
	 * @return false if any operation fails.
	 */
	bool atomicWriteCache(
	    const std::filesystem::path& cachePath,
	    std::vector<std::string>& cache
	) {

		std::string output;
		output.reserve(trimCacheToByteLimit(cache));

		for (const auto& entry : cache) {
			output += entry;
			output += '\n';
		}

		const std::filesystem::path parentPath = cachePath.parent_path();

		std::string tmpPath =
		    (parentPath / "iso_commander_database_saved_XXXXXX").string();

		int tmpFd = posix::mkstemp(tmpPath.data());
		if (tmpFd == -1) return false;

		auto cleanupTmp = [&]() {

			if (tmpFd != -1) {
				posix::close(tmpFd);
				tmpFd = -1;
			}

			posix::unlink(tmpPath.c_str());

		};

		if (posix::fchmod(tmpFd, 0644) == -1) {
			cleanupTmp();
			return false;
		}

		std::size_t written = 0;

		while (written < output.size()) {
			posix::ssize_t n = posix::write(
			    tmpFd,
			    output.data() + written,
			    output.size() - written
			);

			if (n == -1 && posix::error() == posix::kEINTR) {
				continue;
			}

			if (n <= 0) {
				cleanupTmp();
				return false;
			}

			written += static_cast<std::size_t>(n);
		}

		if (posix::fsync(tmpFd) == -1) {
			cleanupTmp();
			return false;
		}

		if (posix::close(tmpFd) == -1) {
			tmpFd = -1;
			posix::unlink(tmpPath.c_str());
			return false;
		}

		tmpFd = -1;

		if (std::rename(tmpPath.c_str(), cachePath.c_str()) == -1) {
			posix::unlink(tmpPath.c_str());
			return false;
		}

		int dirFd = posix::open(parentPath.c_str(), posix::kO_RDONLY | posix::kO_DIRECTORY);
		if (dirFd == -1) return false;

		bool syncSuccess = posix::fsync(dirFd) == 0;
		posix::close(dirFd);

		return syncSuccess;

	}

} // namespace

/**
 * @brief Saves new ISO file paths to the database, merging with existing entries.
 *
 * Creates GlobalState::databaseDirectory if absent, then acquires dbFileMutex
 * and reads existing entries from the database under a shared flock.
 * Deduplicates incoming paths against the existing cache and against each other
 * via an unordered_set of string_views, then appends new entries directly to
 * the cache and trims it to GlobalState::maxDatabaseSize bytes, including newlines.
 *
 * @param discoveredISO Vector of ISO file paths to add.
 * @param newISOFound Set to true if at least one new entry was added.
 * @return true if new entries were written successfully.
 * @return false if no new entries were found, or if an I/O error occurred.
 */
bool saveToDatabase(
    const std::vector<std::string>& discoveredISO,
    bool* newISOFound
) {

	if (newISOFound) {
		*newISOFound = false;
	}

	std::filesystem::path cachePath = GlobalState::databaseDirectory;
	cachePath /= GlobalState::databaseFilename;

	if (!ensureDatabaseDirectory(GlobalState::databaseDirectory)) {
		return false;
	}

	std::lock_guard<std::mutex> fileLock(dbFileMutex);

	std::vector<std::string> combinedCache = readExistingCache(cachePath);
	const std::size_t oldSize = combinedCache.size();

	// Reserve up front: no reallocation, so the string_views below stay valid.
	combinedCache.reserve(oldSize + discoveredISO.size());

	// Dedupe by view: no per-path string copies.
	std::unordered_set<std::string_view> seen;
	seen.reserve(oldSize + discoveredISO.size());

	for (const auto& s : combinedCache) {
		seen.insert(s);
	}

	// Append new paths straight into combinedCache.
	for (const auto& iso : discoveredISO) {
		if (seen.insert(iso).second) {
			combinedCache.push_back(iso);
		}
	}

	if (combinedCache.size() == oldSize) {
		return false;
	}

	if (!atomicWriteCache(cachePath, combinedCache)) {
		return false;
	}

	if (newISOFound) {
		*newISOFound = true;
	}

	GlobalState::isoListDirty.store(true);
	return true;

}

/**
 * @brief Passes successfully operated ISO file paths to the database.
 *
 * Accepts a semicolon-separated list of destination paths produced by a
 * completed copy or move operation, splits it into individual paths, and
 * forwards them to saveToDatabase() in a single batch call.
 *
 * @param filePathsStr Semicolon-delimited string of destination ISO paths.
 *
 * @note Paths are assumed valid; no filesystem validation is performed.
 */
void updateDatabaseAfterOperations(const std::string& filePathsStr) {

	std::vector<std::string> allIsoFiles;
	std::istringstream iss(filePathsStr);
	std::string path;

	while (std::getline(iss, path, ';')) {
		if (!path.empty()) {
			allIsoFiles.push_back(std::move(path));
		}
	}

	if (!allIsoFiles.empty()) {
		saveToDatabase(allIsoFiles, nullptr);
	}

}

/**
 * @brief Loads the ISO database from file into memory.
 *
 * Acquires dbFileMutex, opens the database with O_RDONLY and takes a shared
 * flock. If the open or flock fails, returns without modifying outList. If
 * fstat fails or the file is empty, clears outList and returns. Otherwise
 * reads the whole file, splits on newline, strips trailing carriage returns,
 * skips empty lines, and replaces outList with the parsed entries.
 *
 * @param outList Reference to vector that will receive the loaded ISO paths.
 */
void loadFromDatabase(std::vector<std::string>& outList) {

	std::lock_guard<std::mutex> fileLock(dbFileMutex);

	int fd = posix::open(GlobalState::databaseFilePath.c_str(), posix::kO_RDONLY);
	if (fd == -1) return;

	if (posix::flock(fd, posix::kLOCK_SH) == -1) {
		posix::close(fd);
		return;
	}

	posix::Stat fileStat;

	if (posix::fstat(fd, &fileStat) == -1 || fileStat.st_size == 0) {
		posix::flock(fd, posix::kLOCK_UN);
		posix::close(fd);
		outList.clear();
		return;
	}

	std::vector<char> buffer(fileStat.st_size);
	posix::ssize_t bytesRead = posix::read(fd, buffer.data(), fileStat.st_size);

	posix::flock(fd, posix::kLOCK_UN);
	posix::close(fd);

	if (bytesRead <= 0 || bytesRead > fileStat.st_size) {
		return;
	}

	std::vector<std::string> loadedFiles;
	const char* start = buffer.data();
	const char* end = buffer.data() + bytesRead;

	while (start < end) {
		const auto* newline = static_cast<const char*>(std::memchr(start, '\n', end - start));
		const char* lineEnd = newline ? newline : end;
		std::string line(start, lineEnd);

		if (!line.empty() && line.back() == '\r') {
			line.pop_back();
		}

		if (!line.empty()) {
			loadedFiles.push_back(std::move(line));
		}

		start = (lineEnd < end) ? lineEnd + 1 : end;
	}

	outList = std::move(loadedFiles);

}

/**
 * @brief Displays database statistics including on-disk and RAM usage.
 *
 * Ignores SIGINT, disables Ctrl-D handling, and creates the ISO database,
 * history, and filter-history files if absent. Then prints capacity, entry
 * counts, and locations for the ISO and history databases, followed by
 * RAM-buffered entry counts for the various caches.
 *
 * @param databaseFilePath Path to the ISO database file.
 * @param maxDatabaseSize Maximum allowed database size, in bytes.
 */
void displayDatabaseStatistics(
    const std::string& databaseFilePath,
    std::uintmax_t maxDatabaseSize
) {

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	auto render = [&] {

		SyncOutput sync;
		clearScrollBuffer();

		auto [label, accent, warning, error, reset, path,
		      highlight, data, str] = resolveDatabaseTheme();

		(void)path;
		(void)highlight;

		try {
			for (const auto& filePath : {
					GlobalState::databaseFilePath,
					GlobalState::historyFilePath,
					GlobalState::filterHistoryFilePath
				}) {
				if (!std::filesystem::exists(filePath)) {
					std::ofstream createFile(filePath);
				}
			}

			std::cout << "\n" << accent << "=== ISO Database ==="
			          << reset << "\n";

			std::uintmax_t fileSizeInBytes =
			    std::filesystem::file_size(databaseFilePath);

			double fileSizeInKB = fileSizeInBytes / 1024.0;
			double cachesizeInKb = maxDatabaseSize / 1024.0;
			double usagePercentage =
			    (fileSizeInBytes * 100.0) / maxDatabaseSize;

			std::cout
			    << "\n" << label << "Capacity: "
			    << data << std::fixed << std::setprecision(0)
			    << fileSizeInKB << "KB/" << cachesizeInKb
			    << "KB (" << std::setprecision(1)
			    << usagePercentage << "%)"
			    << "\n" << label << "Entries:  "
			    << data << countNonEmptyLines(GlobalState::databaseFilePath)
			    << "\n" << label << "Location: "
			    << data << "'" << databaseFilePath << "'"
			    << reset << "\n";

			std::cout
			    << "\n" << accent << "=== History Database ==="
			    << reset << "\n"
			    << "\n" << label << "FolderPath Entries: "
			    << data << countNonEmptyLines(GlobalState::historyFilePath)
			    << "/" << GlobalState::MAX_HISTORY_LINES
			    << "\n" << label << "Location: "
			    << data << "'" << GlobalState::historyFilePath << "'"
			    << "\n\n" << label << "FilterTerm Entries: "
			    << data << countNonEmptyLines(GlobalState::filterHistoryFilePath)
			    << "/" << GlobalState::MAX_HISTORY_PATTERN_LINES
			    << "\n" << label << "Location: "
			    << data << "'" << GlobalState::filterHistoryFilePath << "'"
			    << std::endl;

			std::cout << "\n" << accent << "=== Buffered Entries ==="
			          << reset << "\n";

			std::cout
			    << str << "\nSTR → RAM: " << data
			    << (GlobalCaches::transformationCache.size() +
			        GlobalCaches::cachedParsesForUmount.size())
			    << "\n";

			std::cout
			    << "\n" << label << "ISO → RAM: "
			    << data << GlobalState::globalIsoFileList.size() << "\n";

			std::cout
			    << "\n" << path << "BIN/IMG → RAM: "
			    << data << imageCaches.entry(ImageCacheStore::Kind::binImg).files.size() << "\n"
			    << path << "DAA/GBI → RAM: "
			    << data << imageCaches.entry(ImageCacheStore::Kind::daaGbi).files.size() << "\n"
			    << path << "MDF → RAM: "
			    << data << imageCaches.entry(ImageCacheStore::Kind::mdfMds).files.size() << "\n"
			    << path << "NRG → RAM: "
			    << data << imageCaches.entry(ImageCacheStore::Kind::nrg).files.size() << "\n"
			    << path << "UIF → RAM: "
			    << data << imageCaches.entry(ImageCacheStore::Kind::uif).files.size() << "\n"
			    << path << "B5I/BWI → RAM: " << data << imageCaches.entry(ImageCacheStore::Kind::b5i).files.size() << "\n"
			    << path << "CDI → RAM: " << data << imageCaches.entry(ImageCacheStore::Kind::cdi).files.size() << "\n"
			    << path << "PDI → RAM: " << data << imageCaches.entry(ImageCacheStore::Kind::pdi).files.size() << "\n";

		} catch (const std::filesystem::filesystem_error& e) {
			std::cerr
			    << "\n" << error
			    << "Error: Unable to access configuration file: "
			    << warning << "'" << GlobalState::configPath << "'"
			    << error << ".\n" << reset;
		}

	};

	pressEnterToReturnWithRepaint(render);

}

/**
 * @brief Handles database management commands.
 *
 * Dispatches database statistics, database clearing, and history-clearing
 * commands based on inputSearch.
 *
 * @param inputSearch Command string to process.
 * @param repaintHeader Callback invoked to repaint the screen header when needed.
 */
void dispatchDatabaseCommands(
    std::string& inputSearch,
    const std::function<void()>& repaintHeader
) {

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	auto db = resolveDatabaseTheme();

	if (inputSearch == "*stats") {
		displayDatabaseStatistics(
		    GlobalState::databaseFilePath,
		    GlobalState::maxDatabaseSize
		);
	} else if (inputSearch == "!clr") {
		std::ofstream ofs(
		    GlobalState::databaseFilePath,
		    std::ofstream::out | std::ofstream::trunc
		);

		if (!ofs) {
			auto render = [&] {

				SyncOutput sync;
				clearScrollBuffer();

				// Screen was just cleared, so the header is always needed here.
				if (repaintHeader) {
					repaintHeader();
				}

				std::cerr
				    << "\n" << db.error
				    << "Error clearing ISO database: "
				    << db.warning << "File missing or inaccessible"
				    << db.error << ".\033[J" << std::endl;

			};

			pressEnterToContinueWithRepaint(render);
		} else {
			ofs.close();
			GlobalCaches::transformationCache.clear();

			bool firstDraw = true;

			auto render = [&] {

				SyncOutput sync;

				if (!firstDraw && repaintHeader) {
					repaintHeader();
				}

				firstDraw = false;

				std::cout
				    << "\n" << db.highlight
				    << "ISO database cleared successfully."
				    << "\033[J" << std::endl;

			};

			pressEnterToContinueWithRepaint(render);

			std::vector<std::string>().swap(
			    GlobalState::globalIsoFileList
			);
		}
	} else if (
	    inputSearch == "!clr_paths" ||
	    inputSearch == "!clr_filter"
	) {
		clearHistory(inputSearch, repaintHeader);
	}

	return;

}
