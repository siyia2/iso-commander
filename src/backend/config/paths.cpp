// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file paths.cpp
 * @brief User-specific paths for application data and configuration.
 */

module isocmd.backend.config.paths;

import std;
import isocmd.backend.platform.posix;

namespace GlobalState {
	/**
	 * @brief Security: 08 — Inspect each existing component with @c lstat when running as root.
	 *
	 * Reject links and non-root owners. Ancestors must be directories and
	 * may be group- or world-writable only with the sticky bit set. An existing
	 * final entry must be a regular file with one hard link and no group or
	 * other write permission.
	 */
	bool safeStatePath(const std::filesystem::path& path) {
		if (posix::geteuid() != 0) {
			return true;
		}
		if (!path.is_absolute()) {
			return false;
		}
		std::filesystem::path prefix;
		for (const auto& part : path) {
			prefix /= part;
			posix::Stat st{};
			if (posix::lstat(prefix.c_str(), &st) != 0) {
				return posix::error() == posix::kENOENT;
			}
			if (st.st_uid != 0) {
				return false;
			}
			if (prefix == path) {
				return posix::isRegular(st.st_mode) && st.st_nlink == 1 && !(st.st_mode & 0022);
			}
			if (!posix::isDirectory(st.st_mode) || ((st.st_mode & 0022) && !(st.st_mode & 01000))) {
				return false;
			}
		}
		return false;
	}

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
