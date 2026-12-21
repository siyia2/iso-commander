// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file isoDatabaseOps.cpp
 * @brief ISO database loading, deduplication and size-limited persistence.
 */

// Maintains the persistent ISO database: scan, add, load and remove missing paths.

module isocmd.database.databaseOps;

import std;
import isocmd.platform.posix;
import isocmd.infra.stringCaches;
import isocmd.infra.isoList;
import isocmd.infra.paths;
import isocmd.infra.threadCaps;
import isocmd.threadpool.workerGroup;

/**
 * @brief Return whether the supplied path resolves to a directory.
 */
bool isValidDirectory(const std::string& path) {
	std::error_code ec;
	return std::filesystem::is_directory(path, ec);
}

/**
 * @brief Normalize a search root while preserving the original filesystem target.
 */
std::optional<std::string> normalizeIsoSearchPath(std::string_view path) {

	namespace fs = std::filesystem;
	const fs::path original(path);
	auto normalized = original.lexically_normal();

	// A symlink followed by ".." may resolve to a different directory than
	// its lexical spelling. Also avoid reviving paths with missing components.
	if (std::any_of(original.begin(), original.end(), [](const fs::path& component) {
			return component == "..";
		})) {
		std::error_code ec;
		if (!fs::equivalent(original, normalized, ec)) {
			normalized = fs::canonical(original, ec);
			if (ec) return std::nullopt;
		}
	}

	if (normalized.has_root_directory() && !normalized.has_relative_path()) return "/";

	std::string result = normalized.string();
	if (result.size() > 1 && result.back() == '/') result.pop_back();
	return result;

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

	std::size_t existingCount = 0;
	processChunks(
		cache.size(), GlobalThreadCaps::CLEAN_THREAD_CAP,
		[&](std::size_t begin, std::size_t end) {
			std::size_t local = 0;
			for (auto i = begin; i < end; ++i) {
				if (posix::access(cache[i].c_str(), posix::kF_OK) != 0) continue;
				pathExists[i] = 1;
				++local;
			}
			return local;
		},
		[&](std::size_t n) { existingCount += n; });
	return existingCount;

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

namespace {

	using DatabaseRows = std::vector<std::string>;

	/// Hold a lock until close. A failed open retains errno for missing-file handling.
	struct LockedFile {
		const int fd;

		explicit LockedFile(int descriptor) : fd(descriptor) {}
		LockedFile(const LockedFile&) = delete;
		LockedFile& operator=(const LockedFile&) = delete;
		~LockedFile() { if (fd >= 0) posix::close(fd); }

		bool lock(int mode) const {
			if (fd < 0) return false;
			while (posix::flock(fd, mode) != 0) {
				if (posix::error() != posix::kEINTR) return false;
			}
			return true;
		}
	};

	// The database inode changes on rename. Lock its stable parent before
	// reading the snapshot and keep it locked through replacement and sync.
	LockedFile databaseDirectory() {
		return LockedFile(posix::open(GlobalState::databaseDirectory.c_str(),
			posix::kO_RDONLY | posix::kO_DIRECTORY | posix::kO_CLOEXEC));
	}

	enum class DatabaseWrite { Import, Prune };

	/**
	 * @brief Preserve the single-write check for cleanup and retry interrupted
	 * and partial writes during imports.
	 */
	bool writeRows(int fd, std::string_view data, DatabaseWrite mode) {
		if (mode == DatabaseWrite::Prune)
			return posix::write(fd, data.data(), data.size()) == static_cast<posix::ssize_t>(data.size());

		while (!data.empty()) {
			const auto n = posix::write(fd, data.data(), data.size());
			if (n < 0 && posix::error() == posix::kEINTR) continue;
			if (n <= 0) return false;
			data.remove_prefix(n);
		}
		return true;
	}

	/**
	 * @brief Serialize the retained suffix and replace the database atomically.
	 * Imports also require a successful close and parent directory sync.
	 */
	bool atomicWriteCache(const LockedFile& directory, DatabaseRows& rows, DatabaseWrite mode) {
		const auto& path = GlobalState::databaseFilePath;
		std::string output;
		output.reserve(trimCacheToByteLimit(rows));
		for (const auto& row : rows) {
			output += row;
			output += '\n';
		}

		const std::filesystem::path parent(GlobalState::databaseDirectory);
		auto temp = (parent / "iso_commander_database_saved_XXXXXX").string();
		const int fd = posix::mkstemp(temp.data());
		if (fd < 0) return false;
		const bool written = posix::fchmod(fd, 0644) == 0 &&
			writeRows(fd, output, mode) && posix::fsync(fd) == 0;
		const bool closed = posix::close(fd) == 0;
		if (!written || (!closed && mode == DatabaseWrite::Import) ||
		    std::rename(temp.c_str(), path.c_str()) != 0) {
			posix::unlink(temp.c_str());
			return false;
		}
		return mode == DatabaseWrite::Prune || posix::fsync(directory.fd) == 0;
	}

	/**
	 * @brief Read the pruning snapshot line by line, keeping its original
	 * newline and embedded-NUL handling separate from the bulk loader.
	 */
	DatabaseRows readPruningSnapshot(DatabaseRows& displayed) {
		LockedFile file{posix::open(GlobalState::databaseFilePath.c_str(), posix::kO_RDONLY)};
		if (file.fd < 0) {
			if (posix::error() == posix::kENOENT) {
				auto lock = isoListStore.lock();
				displayed.clear();
			}
			return {};
		}
		if (!file.lock(posix::kLOCK_SH)) return {};
		const int copy = posix::dup(file.fd);
		if (copy < 0) return {};
		auto* stream = posix::fdopen(copy, "r");
		if (!stream) {
			posix::close(copy);
			return {};
		}

		DatabaseRows rows;
		char* buffer = nullptr;
		std::size_t size = 0;
		while (posix::getline(&buffer, &size, stream) != -1) {
			std::string_view line(buffer);
			if (line.ends_with('\n')) line.remove_suffix(1);
			if (!line.empty()) rows.emplace_back(line);
		}
		std::free(buffer);
		const bool complete = std::feof(stream) && !std::ferror(stream);
		if (std::fclose(stream) != 0 || !complete) return {};
		return rows;
	}

} // namespace

/**
 * @brief Publish surviving paths only after the on-disk replacement succeeds.
 */
void removeNonExistentPathsFromDatabase(DatabaseRows& displayed) {
	DatabaseRows retained;
	{
		std::lock_guard fileLock(dbFileMutex);
		const auto directory = databaseDirectory();
		if (directory.fd < 0) {
			if (posix::error() == posix::kENOENT) {
				auto lock = isoListStore.lock();
				displayed.clear();
			}
			return;
		}
		if (!directory.lock(posix::kLOCK_EX)) return;
		auto rows = readPruningSnapshot(displayed);
		if (rows.empty()) return;
		std::vector<int> exists(rows.size());
		const auto count = checkPathsParallel(rows, exists);
		if (count == rows.size()) return;
		retained.reserve(count);
		for (std::size_t i = 0; i < rows.size(); ++i) {
			if (exists[i]) retained.push_back(std::move(rows[i]));
		}
		if (!atomicWriteCache(directory, retained, DatabaseWrite::Prune)) return;
		isoListStore.markDirty();
	}
	auto lock = isoListStore.lock();
	displayed = std::move(retained);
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

		std::error_code ec;
		if (std::filesystem::exists(dir, ec)) return std::filesystem::is_directory(dir, ec);
		if (ec) return false;
		// Another importer may have created the directory after our probe.
		std::filesystem::create_directories(dir, ec);
		return !ec;

	}

	/// Never merge new rows into a partial snapshot.
	bool readSnapshot(int fd, std::string& buffer) {
		posix::Stat info{};
		if (posix::fstat(fd, &info) != 0 || !posix::isRegular(info.st_mode)) return false;
		buffer.resize(info.st_size);
		std::size_t offset = 0;
		while (offset < buffer.size()) {
			const auto n = posix::read(fd, buffer.data() + offset, buffer.size() - offset);
			if (n < 0 && posix::error() == posix::kEINTR) continue;
			if (n <= 0) return false;
			offset += n;
		}
		return true;
	}

	/// A missing database allows first import and leaves an existing display unchanged.
	bool readExistingCache(DatabaseRows& paths) {
		std::string buffer;
		{
			LockedFile file{posix::open(GlobalState::databaseFilePath.c_str(), posix::kO_RDONLY | posix::kO_CLOEXEC)};
			if (file.fd < 0) return posix::error() == posix::kENOENT;
			if (!file.lock(posix::kLOCK_SH) || !readSnapshot(file.fd, buffer)) return false;
		}

		std::vector<std::string> loaded;
		for (auto row : std::views::split(buffer, '\n')) {
			std::string_view line(row.begin(), row.end());
			if (line.ends_with('\r')) line.remove_suffix(1);
			if (!line.empty()) loaded.emplace_back(line);
		}
		paths = std::move(loaded);
		return true;
	}

} // namespace

/**
 * @brief Saves new ISO file paths to the database, merging with existing entries.
 *
 * Creates GlobalState::databaseDirectory if absent, then acquires dbFileMutex
 * and locks the directory exclusively for the entire read/merge/replace transaction.
 * Deduplicates incoming paths against the existing cache and against each other
 * via an unordered_set of string_views, then appends new entries directly to
 * the cache and trims it to GlobalState::maxDatabaseSize bytes, including newlines.
 *
 * - @p discoveredISO Vector of ISO file paths to add.
 * - @p newISOFound Set to true if at least one new entry was added.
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

	if (!ensureDatabaseDirectory(GlobalState::databaseDirectory)) return false;

	std::lock_guard<std::mutex> fileLock(dbFileMutex);

	const auto directory = databaseDirectory();
	if (!directory.lock(posix::kLOCK_EX)) return false;
	std::vector<std::string> combinedCache;
	if (!readExistingCache(combinedCache)) return false;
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

	if (combinedCache.size() == oldSize) return false;

	if (!atomicWriteCache(directory, combinedCache, DatabaseWrite::Import)) return false;

	if (newISOFound) {
		*newISOFound = true;
	}

	isoListStore.markDirty();
	return true;

}

/**
 * @brief Loads the ISO database from file into memory.
 *
 * Acquires dbFileMutex, opens the database with O_RDONLY and takes a shared
 * flock. If the open or flock fails, returns without modifying outList. An
 * empty file clears outList. Read errors leave the previous list intact. Otherwise
 * reads the whole file, splits on newline, strips trailing carriage returns,
 * skips empty lines, and replaces outList with the parsed entries.
 *
 * - @p outList Reference to vector that will receive the loaded ISO paths.
 */
void loadFromDatabase(std::vector<std::string>& outList) {

	std::lock_guard<std::mutex> fileLock(dbFileMutex);
	const auto directory = databaseDirectory();
	if (directory.lock(posix::kLOCK_SH)) readExistingCache(outList);
}

/**
 * @brief Truncates the persistent ISO database and invalidates transformed entries.
 */
bool clearIsoDatabase() {

	std::lock_guard<std::mutex> fileLock(dbFileMutex);
	const auto directory = databaseDirectory();
	if (!directory.lock(posix::kLOCK_EX)) return false;
	std::ofstream ofs(GlobalState::databaseFilePath, std::ios::out | std::ios::trunc);
	if (!ofs) return false;

	ofs.close();
	if (!ofs) return false;
	GlobalCaches::transformationCache.clear();
	return true;

}

/**
 * @brief Clear the in-memory ISO list under its synchronization policy.
 */
void clearIsoDatabaseList() {

	isoListStore.release();

}
