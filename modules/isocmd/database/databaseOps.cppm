// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file databaseOps.cppm
 * @brief ISO database persistence, path normalization and background imports.
 */

export module isocmd.database.databaseOps;

import std;
import isocmd.infra.refreshState;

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

	// --- Database Synchronization ---

	/**
	 * @brief Loads ISO paths from the database into an output list.
	 *
	 * @param globalIsoFileList Vector to receive the loaded ISO paths.
	 */
	void loadFromDatabase(std::vector<std::string>& globalIsoFileList);

	/**
	 * @brief Adds discovered ISO paths to the persistent database.
	 *
	 * Duplicate paths are ignored. Oldest entries are evicted as needed to keep
	 * the serialized database within its 1 MiB byte limit. The process-local
	 * mutex and persistent sidecar writer lock cover the entire read/merge/write
	 * transaction. All cooperating writers must retain the same sidecar inode.
	 *
	 * @param globalIsoFileList Discovered ISO paths to merge into the database.
	 * @param newISOFound Optional output flag set to true if new paths were saved.
	 * @return true if new entries were successfully saved; false otherwise.
	 */
	bool saveToDatabase(
		const std::vector<std::string>& globalIsoFileList,
		bool* newISOFound
	);

	/**
	 * @brief Removes database entries whose paths no longer exist on disk.
	 *
	 * Updates the supplied in-memory ISO list when the database is successfully
	 * rewritten after removing missing paths. Uses the same exclusive transaction
	 * lock as imports and clearing.
	 *
	 * @param globalIsoFileList In-memory ISO path list to synchronize.
	 */
	void removeNonExistentPathsFromDatabase(
		std::vector<std::string>& globalIsoFileList
	);

	/**
	 * @brief Truncates the ISO database under the exclusive writer lock and clears
	 * transformed entries on success.
	 */
	bool clearIsoDatabase();

	/**
	 * @brief Releases the in-memory ISO list after interactive confirmation.
	 */
	void clearIsoDatabaseList();

	// --- Background Import ---

	/**
	 * @brief Imports ISO files from directory paths recorded in the history file.
	 *
	 * Runs the import asynchronously, traverses eligible directories, and saves
	 * discovered ISO paths to the database without blocking the UI thread.
	 *
	 * @param state Shared refresh state containing cancellation and synchronization
	 *              information.
	 */
	void backgroundDatabaseImport(std::shared_ptr<RefreshState> state);

}
