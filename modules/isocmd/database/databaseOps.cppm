// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.database.databaseOps;

import std;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

// Forward Declarations
struct RefreshState;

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
 * the serialized database within its 1 MiB byte limit.
 *
 * @param globalIsoFileList Paths to add to the database.
 * @param newISOFound Optional output flag set to true if new paths were saved.
 * @return true if new entries were successfully saved; false otherwise.
 */
bool saveToDatabase(
	const std::vector<std::string>& globalIsoFileList,
	bool* newISOFound
);

/**
 * @brief Refreshes the ISO database using the configured scan and history options.
 *
 * @param promptFlag    Whether interactive prompts are enabled.
 * @param maxDepth      Maximum traversal depth; -1 means unlimited.
 * @param filterHistory Whether history paths should be filtered before scanning.
 * @param newISOFound   Output flag indicating whether new ISO entries were found.
 */
void refreshForDatabase(
	bool promptFlag,
	int maxDepth,
	bool filterHistory,
	bool& newISOFound
);

/**
 * @brief Removes database entries whose paths no longer exist on disk.
 *
 * Updates the supplied in-memory ISO list when the database is successfully
 * rewritten after removing missing paths.
 *
 * @param globalIsoFileList In-memory ISO path list to synchronize.
 */
void removeNonExistentPathsFromDatabase(
	std::vector<std::string>& globalIsoFileList
);

/** Truncates the ISO database and clears transformed entries on success. */
bool clearIsoDatabase();

/** Releases the in-memory ISO list after interactive confirmation. */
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

} // extern "C++"
