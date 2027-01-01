// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file storage.cppm
 * @brief ISO database persistence, path normalization and cleanup.
 */

export module isocmd.backend.database.storage;

import std;

export {
	/**
	 * @brief Checks whether a path exists and refers to a directory.
	 *
	 * @param path Path to check.
	 * @return true if the path is an existing directory, false otherwise.
	 */
	bool isValidDirectory(const std::string& path);

	/**
	 * @brief Normalizes an ISO search root without changing its filesystem target.
	 *
	 * Removes redundant separators, dot components and trailing slashes (except
	 * the root). Parent components that cannot be safely collapsed lexically are
	 * resolved through the filesystem. Explicit symlink roots remain unchanged.
	 * @return Normalized path, or nullopt if parent traversal cannot be resolved.
	 */
	std::optional<std::string> normalizeIsoSearchPath(std::string_view path);

	/**
	 * @brief Loads ISO paths from the database into an output list.
	 *
	 * @param globalIsoFileList Replaced only after a complete read. A missing or
	 * unreadable file leaves the previous list intact.
	 */
	void loadFromDatabase(std::vector<std::string>& globalIsoFileList);

	/** @brief Distinguish a failed merge from a successful no-op or replacement. */
	enum class DatabaseSaveStatus { Failed, Unchanged, Updated };

	/** @brief Merge outcome and number of unique new paths retained after eviction. */
	struct DatabaseSaveResult {
		DatabaseSaveStatus status = DatabaseSaveStatus::Failed;
		std::size_t added = 0;
	};

	/**
	 * @brief Merge discovered paths under the sidecar lock.
	 *
	 * Keep the newest complete rows within the configured limit. Cancellation can stop
	 * publication up to replacement. A failed read cannot seed a new file.
	 */
	DatabaseSaveResult saveToDatabase(const std::vector<std::string>& discoveredISO,
		const std::atomic<bool>* cancelled = nullptr);

	/**
	 * @brief Prune missing paths and symbolic file links from the ISO database.
	 *
	 * Uses the same exclusive transaction lock as imports and clearing. Mark
	 * the live list dirty after pruning or observing an empty/missing database.
	 * The loader needs the previous live snapshot to identify additions.
	 *
	 * @param retainedRows Optional private output for a pruned or empty snapshot.
	 * Leave unchanged on failure or when all nonempty rows survive.
	 */
	void removeNonExistentPathsFromDatabase(std::vector<std::string>* retainedRows = nullptr);

	/** @brief Choose the ISO database, folder history or filter history for clearing. */
	enum class DatabaseKind { Iso, Folder, Filter };
	/** @brief A missing file counts as AlreadyEmpty. An unsafe or failed access is Inaccessible. */
	enum class ClearResult { Cleared, AlreadyEmpty, Inaccessible };

	/** @brief Clear an existing locked database without creating missing data files. */
	ClearResult clearDatabase(DatabaseKind kind);

	/**
	 * @brief Releases the in-memory ISO list after interactive confirmation.
	 */
	void clearIsoDatabaseList();
}
