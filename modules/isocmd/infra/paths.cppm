// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file paths.cppm
 * @brief Locations of persistent application data and configuration files.
 */

export module isocmd.infra.paths;

import std;

export {

	namespace GlobalState {

		/// Directory containing the ISO database and input history files.
		extern const std::string databaseDirectory;

		/// Filename of the persistent ISO database.
		extern const std::string databaseFilename;

		/// Full path to the persistent ISO database.
		extern const std::string databaseFilePath;

		/// Full path to the directory input history file.
		extern const std::string historyFilePath;

		/// Full path to the filter input history file.
		extern const std::string filterHistoryFilePath;

		/// Directory containing the user configuration file.
		extern const std::string configDirectory;

		/// Full path to the user configuration file.
		extern const std::string configPath;

		/// Maximum number of retained directory history entries.
		inline int MAX_HISTORY_LINES         = 30;

		/// Maximum number of retained filter history entries.
		inline int MAX_HISTORY_PATTERN_LINES = 15;

		/// Maximum database size in bytes (1 MiB, including newline separators).
		inline constexpr std::uintmax_t maxDatabaseSize = 1024 * 1024 * 1;

	} // namespace GlobalState

}
