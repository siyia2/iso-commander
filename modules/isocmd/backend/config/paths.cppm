// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file paths.cppm
 * @brief Locations of persistent application data and configuration files.
 */

export module isocmd.backend.config.paths;

import std;

export {
	namespace GlobalState {
		/**
		 * @brief Security: 08 — Check whether privileged code may use a state path.
		 *
		 * @param path Configuration, database, lock or history filename.
		 * @return True for non-root callers. For root, require an absolute path
		 * with trusted existing components. The first missing component permits
		 * creation. Other lookup failures reject the path.
		 * @note This checks metadata at lookup time. It does not pin the path
		 * or replace checks on the descriptor used for I/O.
		 */
		bool safeStatePath(const std::filesystem::path& path);

		/** @brief Directory containing the ISO database and input history files. */
		extern const std::string databaseDirectory;

		/** @brief Filename of the persistent ISO database. */
		extern const std::string databaseFilename;

		/** @brief Full path to the persistent ISO database. */
		extern const std::string databaseFilePath;

		/** @brief Full path to the directory input history file. */
		extern const std::string historyFilePath;

		/** @brief Full path to the filter input history file. */
		extern const std::string filterHistoryFilePath;

		/** @brief Directory containing the user configuration file. */
		extern const std::string configDirectory;

		/** @brief Full path to the user configuration file. */
		extern const std::string configPath;

		/** @brief Maximum number of retained directory history entries. */
		inline int MAX_HISTORY_LINES         = 30;

		/** @brief Maximum number of retained filter history entries. */
		inline int MAX_HISTORY_PATTERN_LINES = 15;

		/** @brief Database byte limit including newlines, shared with background writers. Zero forbids eviction after a config read failure. */
		inline std::atomic<std::size_t> maxDatabaseSize{1024 * 1024};
	} // namespace GlobalState
}
