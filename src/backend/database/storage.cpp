// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file storage.cpp
 * @brief ISO database loading, deduplication and size-limited persistence.
 */

/**
 * Maintains the persistent ISO database: scan, add, load and remove missing paths.
 */

module isocmd.backend.database.storage;

import std;
import isocmd.backend.platform.posix;
import isocmd.backend.text.caches;
import isocmd.backend.database.isoList;
import isocmd.backend.config.paths;
import isocmd.backend.threadpool.threadCaps;
import isocmd.backend.threadpool.workerGroup;

bool isValidDirectory(const std::string& path) {
	std::error_code ec;
	return std::filesystem::is_directory(path, ec);
}

/**
 * @brief Normalize a search root while preserving the original filesystem target.
 */
std::optional<std::string> normalizeIsoSearchPath(std::string_view path) {
	namespace fs = std::filesystem;
	// A plain absolute path needs only trailing-slash removal. Keep dot
	// components and repeated separators on the filesystem-aware path below.
	if (path.starts_with('/') && !path.contains("/.") && !path.contains("//")) {
		std::string result(path);
		if (result.size() > 1 && result.back() == '/') {
			result.pop_back();
		}
		return result;
	}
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
			if (ec) {
				return std::nullopt;
			}
		}
	}

	if (normalized.has_root_directory() && !normalized.has_relative_path()) {
		return "/";
	}

	std::string result = normalized.string();
	if (result.size() > 1 && result.back() == '/') {
		result.pop_back();
	}
	return result;
}

/**
 * Local ISO Database mutex
 */
namespace {
	std::mutex dbFileMutex;
} // namespace

/**
 * @brief Checks the existence of cached database paths in parallel using the static thread pool.
 *
 * Divides the workload into chunks across available worker threads (up to
 * GlobalThreadCaps::CLEAN_THREAD_CAP) and excludes confirmed missing paths and final symbolic links.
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
				posix::Stat entry{};
				if (posix::lstat(cache[i].c_str(), &entry) == 0) {
					if (posix::isSymlink(entry.st_mode)) {
						continue;
					}
				} else {
					const int error = posix::error();
					if (error == posix::kENOENT || error == posix::kENOTDIR) {
						continue;
					}
				}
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
 * @return Serialized size including newlines, or no value if trimming would require an unknown limit.
 */
template <class Row>
static std::optional<std::size_t> trimCacheToByteLimit(std::vector<Row>& cache) {
	const auto configured = GlobalState::maxDatabaseSize.load(std::memory_order_relaxed);
	// All valid limits allow at least 1 MiB. Never evict rows based on that fallback.
	const auto limit = configured ? configured : 1024 * 1024;
	std::size_t remaining = limit;
	auto first = cache.end();
	while (first != cache.begin()) {
		const auto previous = std::prev(first);
		if (previous->size() >= remaining) {
			break;
		}
		remaining -= previous->size() + 1;
		first = previous;
	}

	if (!configured && first != cache.begin()) {
		return std::nullopt;
	}
	cache.erase(cache.begin(), first);
	return limit - remaining;
}

namespace {
	using DatabaseRows = std::vector<std::string>;

	/**
	 * @brief Own a locked descriptor for the lifetime of a database operation.
	 */
	struct Snapshot {
		int fd;

		/**
		 * @brief Unlock the database before closing the original descriptor.
		 */
		~Snapshot() {
			if (fd < 0) {
				return;
			}
			posix::flock(fd, posix::kLOCK_UN);
			posix::close(fd);
		}
	};

	/** @brief Acquire the stable cross-process writer lock before reading or modifying the database. */
	int lockDatabaseWriter(const std::atomic<bool>* cancelled = nullptr) {
		const auto path = GlobalState::databaseFilePath + ".lock";
		if (!GlobalState::safeStatePath(path)) {
			return -1;
		}
		const int fd = posix::open(path.c_str(), posix::kO_RDWR | posix::kO_CREAT |
			posix::kO_CLOEXEC | posix::kO_NOFOLLOW, 0600);
		if (fd < 0) {
			return -1;
		}
		while (posix::flock(fd, posix::kLOCK_EX) != 0) {
			if (posix::error() == posix::kEINTR && !(cancelled && cancelled->load())) {
				continue;
			}
			posix::close(fd);
			return -1;
		}
		return fd;
	}

	/** @brief Select the write policy for importing paths or pruning stale entries. */
	enum class DatabaseWrite { Import, Prune };

	/**
	 * @brief Preserve the single-write check for cleanup and retry interrupted
	 * and partial writes during imports.
	 */
	bool writeRows(int fd, std::string_view data, DatabaseWrite mode) {
		if (mode == DatabaseWrite::Prune) {
			return posix::write(fd, data.data(), data.size()) == static_cast<posix::ssize_t>(data.size());
		}

		return posix::writeAll(fd, data.data(), data.size());
	}

	/**
	 * @brief Flush the renamed file's directory for imports.
	 */
	bool syncDirectory(const std::filesystem::path& directory) {
		const int fd = posix::open(directory.c_str(), posix::kO_RDONLY | posix::kO_DIRECTORY);
		if (fd < 0) {
			return false;
		}
		const bool synced = posix::fsync(fd) == 0;
		posix::close(fd);
		return synced;
	}

	/**
	 * @brief Serialize the retained suffix and replace the database atomically.
	 * Imports also require successful parent directory sync.
	 */
	template <class Row>
	bool atomicWriteCache(const std::filesystem::path& path, std::vector<Row>& rows, DatabaseWrite mode,
		const std::atomic<bool>* cancelled = nullptr) {
		const auto bytes = trimCacheToByteLimit(rows);
		if (!bytes) {
			return false;
		}
		std::string output;
		output.reserve(*bytes);
		for (const auto& row : rows) {
			output += row;
			output += '\n';
		}

		const auto parent = path.parent_path();
		auto temp = (parent / "iso_commander_database_saved_XXXXXX").string();
		const int fd = posix::mkstemp(temp.data());
		if (fd < 0) {
			return false;
		}
		const bool written = posix::fchmod(fd, 0644) == 0 &&
			writeRows(fd, output, mode) && posix::fsync(fd) == 0;
		const bool closed = posix::close(fd) == 0;
		if (!written || !closed || (cancelled && cancelled->load()) ||
		    std::rename(temp.c_str(), path.c_str()) != 0) {
			posix::unlink(temp.c_str());
			return false;
		}
		return mode == DatabaseWrite::Prune || syncDirectory(parent);
	}

	/** @brief Only Missing allows an import to start from an absent database. */
	enum class SnapshotStatus { Loaded, Missing, Failed };

	/**
	 * @brief Security: 08 — Read a complete snapshot through a locked regular-file descriptor.
	 *
	 * Apply the privileged path policy before opening. Use @c O_NOFOLLOW
	 * for the final component and verify file type and size before reading.
	 * Only a missing file can start an empty import after path validation.
	 */
	SnapshotStatus readSnapshot(const std::filesystem::path& path, std::string& buffer) {
		if (!GlobalState::safeStatePath(path)) {
			return SnapshotStatus::Failed;
		}
		Snapshot file{posix::open(path.c_str(), posix::kO_RDONLY | posix::kO_CLOEXEC | posix::kO_NONBLOCK | posix::kO_NOFOLLOW)};
		if (file.fd < 0) {
			return posix::error() == posix::kENOENT ? SnapshotStatus::Missing : SnapshotStatus::Failed;
		}
		if (posix::flock(file.fd, posix::kLOCK_SH) != 0) {
			return SnapshotStatus::Failed;
		}
		posix::Stat info{};
		if (posix::fstat(file.fd, &info) != 0 || !posix::isRegular(info.st_mode) ||
			!std::in_range<std::size_t>(info.st_size)) {
			return SnapshotStatus::Failed;
		}
		buffer.resize(info.st_size);
		std::size_t offset = 0;
		while (offset < buffer.size()) {
			const auto n = posix::read(file.fd, buffer.data() + offset, buffer.size() - offset);
			if (n < 0 && posix::error() == posix::kEINTR) {
				continue;
			}
			if (n <= 0) {
				return SnapshotStatus::Failed;
			}
			offset += n;
		}
		return SnapshotStatus::Loaded;
	}

	/** @brief Loads own their paths. Imports borrow the snapshot until serialization finishes. */
	template <class Row>
	std::vector<Row> parseRows(std::string_view buffer) {
		std::vector<Row> loaded;
		while (!buffer.empty()) {
			const auto end = buffer.find('\n');
			auto line = buffer.substr(0, end);
			buffer.remove_prefix(end == std::string_view::npos ? buffer.size() : end + 1);
			if (line.ends_with('\r')) {
				line.remove_suffix(1);
			}
			if (!line.empty()) {
				loaded.emplace_back(line);
			}
		}
		return loaded;
	}

	/** @brief Keep the previous list intact on missing or unreadable snapshots. */
	SnapshotStatus readExistingCache(const std::filesystem::path& path, DatabaseRows& paths) {
		std::string buffer;
		const auto status = readSnapshot(path, buffer);
		if (status == SnapshotStatus::Loaded) {
			paths = parseRows<std::string>(buffer);
		}
		return status;
	}
} // namespace

void removeNonExistentPathsFromDatabase(DatabaseRows* retainedRows) {
	DatabaseRows retained;
	{
		std::lock_guard fileLock(dbFileMutex);
		Snapshot writer{lockDatabaseWriter()};
		if (writer.fd < 0) {
			return;
		}
		DatabaseRows rows;
		const auto status = readExistingCache(GlobalState::databaseFilePath, rows);
		if (status == SnapshotStatus::Failed) {
			return;
		}
		if (rows.empty()) {
			isoListStore.markDirty();
			if (retainedRows) {
				retainedRows->clear();
			}
			return;
		}
		std::vector<int> exists(rows.size());
		const auto count = checkPathsParallel(rows, exists);
		if (count == rows.size()) {
			return;
		}
		retained.reserve(count);
		for (std::size_t i = 0; i < rows.size(); ++i) {
			if (exists[i]) {
				retained.push_back(std::move(rows[i]));
			}
		}
		if (!atomicWriteCache(GlobalState::databaseFilePath, retained, DatabaseWrite::Prune)) {
			return;
		}
		isoListStore.markDirty();
	}
	if (retainedRows) {
		*retainedRows = std::move(retained);
	}
}

namespace {
	/**
	 * @brief Ensures the database directory exists and is a valid directory.
	 *
	 * @param dir Const reference to the filesystem path of the database directory.
	 * Concurrent creation by another process is accepted as success.
	 *
	 * @return true if the directory exists and is valid, or was successfully created.
	 * @return false if creation failed or the path exists but is not a directory.
	 */
	bool ensureDatabaseDirectory(const std::filesystem::path& dir) {
		std::error_code ec;
		std::filesystem::create_directories(dir, ec);
		if (ec) {
			return false;
		}

		return std::filesystem::is_directory(dir, ec);
	}
} // namespace

/** @brief Append valid new paths as views into the caller-owned import batch. */
static std::size_t appendUniqueRows(std::vector<std::string_view>& combinedCache,
	const DatabaseRows& discoveredISO) {
	// An identical ordered batch cannot contribute any new records.
	const std::size_t oldSize = combinedCache.size();
	if (oldSize == discoveredISO.size() &&
		std::equal(combinedCache.begin(), combinedCache.end(), discoveredISO.begin())) {
		return 0;
	}

	std::unordered_set<std::string_view> seen;
	seen.reserve(oldSize + discoveredISO.size());

	for (const auto& s : combinedCache) {
		seen.insert(s);
	}

	// Append new paths straight into combinedCache.
	for (const auto& iso : discoveredISO) {
		if (iso.contains('\r') || iso.contains('\n') || iso.contains('\0')) {
			continue;
		}
		if (seen.insert(iso).second) {
			combinedCache.push_back(iso);
		}
	}

	return combinedCache.size() - oldSize;
}

/**
 * @brief Security: 05 — Merge paths without introducing extra database records.
 *
 * The database stores one path per line. Skip new paths containing CR,
 * LF or NUL before deduplication. Never split or rewrite such a path.
 * Valid paths in the same batch remain eligible for import.
 */
DatabaseSaveResult saveToDatabase(const std::vector<std::string>& discoveredISO,
	const std::atomic<bool>* cancelled) {
	if (discoveredISO.empty()) {
		return {DatabaseSaveStatus::Unchanged};
	}
	std::filesystem::path cachePath = GlobalState::databaseDirectory;
	cachePath /= GlobalState::databaseFilename;

	if (!GlobalState::safeStatePath(cachePath) || !ensureDatabaseDirectory(GlobalState::databaseDirectory)) {
		return {};
	}

	std::lock_guard<std::mutex> fileLock(dbFileMutex);

	Snapshot writer{lockDatabaseWriter(cancelled)};
	if (writer.fd < 0 || (cancelled && cancelled->load())) {
		return {};
	}

	std::string snapshot;
	if (readSnapshot(cachePath, snapshot) == SnapshotStatus::Failed) {
		return {};
	}

	// Both backing stores remain unchanged through the atomic write.
	auto combinedCache = parseRows<std::string_view>(snapshot);
	const auto added = appendUniqueRows(combinedCache, discoveredISO);
	if (!added) {
		return {DatabaseSaveStatus::Unchanged};
	}

	if (!atomicWriteCache(cachePath, combinedCache, DatabaseWrite::Import, cancelled)) {
		return {};
	}

	isoListStore.markDirty();
	return {DatabaseSaveStatus::Updated, std::min(added, combinedCache.size())};
}

/** @brief Replace the list only after reading an entire database snapshot. */
void loadFromDatabase(std::vector<std::string>& outList) {
	std::lock_guard<std::mutex> fileLock(dbFileMutex);
	readExistingCache(GlobalState::databaseFilePath, outList);
}

/**
 * @brief Security: 08 — Check and truncate the same locked file.
 *
 * Refuse a final symlink, a nonregular file or multiple hard links.
 * Truncating a shared inode would also clear every other name for it.
 */
static ClearResult clearDatabaseFile(const std::string& path) {
	if (!GlobalState::safeStatePath(path)) {
		return ClearResult::Inaccessible;
	}
	Snapshot file{posix::open(path.c_str(), posix::kO_WRONLY | posix::kO_CLOEXEC | posix::kO_NONBLOCK | posix::kO_NOFOLLOW)};
	if (file.fd < 0) {
		return posix::error() == posix::kENOENT ? ClearResult::AlreadyEmpty : ClearResult::Inaccessible;
	}
	while (posix::flock(file.fd, posix::kLOCK_EX) != 0) {
		if (posix::error() != posix::kEINTR) {
			return ClearResult::Inaccessible;
		}
	}
	posix::Stat info{};
	if (posix::fstat(file.fd, &info) != 0 || !posix::isRegular(info.st_mode) || info.st_nlink != 1) {
		return ClearResult::Inaccessible;
	}
	if (info.st_size == 0) {
		return ClearResult::AlreadyEmpty;
	}
	if (posix::ftruncate(file.fd, 0) != 0) {
		return ClearResult::Inaccessible;
	}
	const bool closed = posix::close(file.fd) == 0;
	file.fd = -1;
	return closed ? ClearResult::Cleared : ClearResult::Inaccessible;
}

/** @brief Serialize ISO database clears with replacement. Lock folder and filter history files independently. */
ClearResult clearDatabase(DatabaseKind kind) {
	if (kind == DatabaseKind::Folder) {
		return clearDatabaseFile(GlobalState::historyFilePath);
	}
	if (kind == DatabaseKind::Filter) {
		return clearDatabaseFile(GlobalState::filterHistoryFilePath);
	}
	std::lock_guard fileLock(dbFileMutex);
	Snapshot writer{lockDatabaseWriter()};
	if (writer.fd < 0) {
		return posix::error() == posix::kENOENT ? ClearResult::AlreadyEmpty : ClearResult::Inaccessible;
	}
	const auto result = clearDatabaseFile(GlobalState::databaseFilePath);
	if (result != ClearResult::Inaccessible) {
		GlobalCaches::transformationCache.clear();
	}
	return result;
}

void clearIsoDatabaseList() {
	isoListStore.release();
}
