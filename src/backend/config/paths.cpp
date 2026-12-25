// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file paths.cpp
 * @brief User-specific paths for application data and configuration.
 */

module isocmd.backend.config.paths;

import std;

namespace GlobalState {
	/** @brief Directory containing the ISO database and input history files. */
	extern const std::string databaseDirectory = std::string(std::getenv("HOME") ? std::getenv("HOME") : "").append("/.local/share/isocmd/database/");

	/** @brief Filename of the persistent ISO database. */
	extern const std::string databaseFilename = "iso_commander_database.txt";

	/** @brief Full path to the persistent ISO database. */
	extern const std::string databaseFilePath = std::string(databaseDirectory).append(databaseFilename);

	/** @brief Full path to the directory input history file. */
	extern const std::string historyFilePath = std::string(databaseDirectory).append("iso_commander_path_database.txt");

	/** @brief Full path to the filter input history file. */
	extern const std::string filterHistoryFilePath = std::string(databaseDirectory).append("iso_commander_filter_database.txt");

	/** @brief Directory containing the user configuration file. */
	extern const std::string configDirectory = std::string(std::getenv("HOME") ? std::getenv("HOME") : "").append("/.config/isocmd/");

	/** @brief Full path to the user configuration file. */
	extern const std::string configPath = std::string(configDirectory).append("config");
} // namespace GlobalState
