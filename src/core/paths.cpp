// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file paths.cpp
 * @brief User-specific paths for application data and configuration.
 */

module isocmd.core.paths;

import std;

namespace GlobalState {
	extern const std::string databaseDirectory = std::string(std::getenv("HOME") ? std::getenv("HOME") : "").append("/.local/share/isocmd/database/");
	extern const std::string databaseFilename  = "iso_commander_database.txt";
	extern const std::string databaseFilePath  = std::string(databaseDirectory).append(databaseFilename);
	extern const std::string historyFilePath   = std::string(databaseDirectory).append("iso_commander_path_database.txt");
	extern const std::string filterHistoryFilePath = std::string(databaseDirectory).append("iso_commander_filter_database.txt");
	extern const std::string configDirectory = std::string(std::getenv("HOME") ? std::getenv("HOME") : "").append("/.config/isocmd/");
	extern const std::string configPath = std::string(configDirectory).append("config");
}
