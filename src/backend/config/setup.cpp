// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file setup.cpp
 * @brief Configuration file setup and option loading.
 */

module isocmd.backend.config.settings;

import std;
import isocmd.backend.platform.posix;
import isocmd.backend.config.paths;
import isocmd.backend.threadpool.threadCaps;
import isocmd.backend.threadpool.threadpool;
import isocmd.backend.config.display;

namespace fs = std::filesystem;

namespace ConfigCache {
	namespace {
		/** @brief Keep the cache layout private to this implementation unit. */
		struct CacheState {
			std::map<std::string, std::string> values;
			std::string path;
		};

		CacheState state;
	} // namespace

	const std::map<std::string, std::string>& values() {
		return state.values;
	}

	bool matches(const std::string& path) {
		return !state.values.empty() && state.path == path;
	}

	void replace(const std::string& path, std::map<std::string, std::string>&& values) {
		state.values = std::move(values);
		state.path = path;
	}

	void set(const std::string& key, const std::string& value) {
		state.values[key] = value;
	}

	void clear() {
		state.values.clear();
		state.path.clear();
	}
} // namespace ConfigCache

namespace ConfigValues {
	extern const std::vector<std::string> base    = {"ash", "black", "charcoal", "gray", "silver", "steel", "white"};
	extern const std::vector<std::string> skin    = {"amber", "black", "cyan", "gray", "green", "purple", "rose", "white"};
	extern const std::vector<std::string> theme   = {"classic", "crimson", "dracula", "forest", "high_contrast",
		"midnight", "mono", "neon", "ocean", "original", "paper",
		"retro", "sakura", "sunset", "tokyo"};
	extern const std::vector<std::string> onOff   = {"off", "on"};
	extern const std::vector<std::string> display = {"compact", "full"};
} // namespace ConfigValues

/**
 * @brief Parse an unsigned decimal string without signs, padding or trailing characters.
 */
template <class Integer> static std::optional<Integer> decimal(std::string_view text) {
	if (text.empty() || text.front() == '-' || (text.size() > 1 && text.front() == '0')) {
		return std::nullopt;
	}
	Integer n{};
	const auto end = text.data() + text.size();
	const auto [ptr, ec] = std::from_chars(text.data(), end, n);
	if (ec != std::errc{} || ptr != end) {
		return std::nullopt;
	}
	return n;
}

/**
 * @brief Check that a decimal value lies within the inclusive setting bounds.
 */
bool isNum(const std::string& v, int min, int max) {
	const auto n = decimal<int>(v);
	return n && *n >= min && *n <= max;
}

/**
 * @brief Check membership in the allowed values or validate the configured numeric range.
 */
bool ConfigEntry::validate(const std::string& value) const {
	return values ? std::ranges::contains(*values, value) : isNum(value, minValue, maxValue);
}

/**
 * @brief Remove spaces and tabs from both ends of a configuration field.
 */
std::string trim(std::string str) {
	if (str.empty()) {
		return str;
	}
	str.erase(0, str.find_first_not_of(" \t"));
	std::size_t last = str.find_last_not_of(" \t");
	if (last != std::string::npos) {
		str.erase(last + 1);
	}
	return str;
}

/**
 * Key, default, help, section, permitted values or numeric bounds.
 */
extern const std::vector<ConfigEntry> CONFIG_ORDERED_DEFAULTS = {
	{"base", "white", "Default state and input color (Tab-complete)", "Appearance Settings",
		&ConfigValues::base},
	{"skin", "white", "Menu and header color (Tab-complete)", "", &ConfigValues::skin},
	{"theme", "original", "List and prompt theme (Tab-complete)", "", &ConfigValues::theme},

	{"auto_update", "off", "Refresh ISO DB on startup using FolderPath history", "General Settings",
		&ConfigValues::onOff},
	{"pagination", "25", "Items per page in list view (0 to disable)", "", nullptr, 0, 1000},

	{"checksum_verification", "off", "Verify USB write integrity (CRC-64)", "Write2USB Settings",
		&ConfigValues::onOff},
	{"buffered_writes", "on", "Use buffered I/O for Windows ISO writes", "", &ConfigValues::onOff},

	{"folder_path_history_lines", "30",
		"Max unique searched FolderPaths to persist in history (0 to disable)", "History Settings", nullptr, 0,
		5000},
	{"filter_history_lines", "15", "Max unique FilterTerms to persist in history (0 to disable)", "", nullptr,
		0, 1000},

	{"filenames_only", "off", "Display only filenames instead of full paths", "Display Modes", &ConfigValues::onOff},
	{"mount_list", "compact", "Display mode for mount operations", "", &ConfigValues::display},
	{"umount_list", "full", "Display mode for unmount operations", "", &ConfigValues::display},
	{"cp_mv_rm_list", "full", "Display mode for file operations", "", &ConfigValues::display},
	{"write2usb_list", "compact", "Display mode for write2usb operations", "", &ConfigValues::display},
	{"convert2iso_lists", "compact", "Display mode for convert2iso operations", "", &ConfigValues::display},

	{"combined_thread_cap", "16", "Maximum threads in the shared pool",
		"Thread Configuration", nullptr, 1, 256},
	{"thread_cap_for_mount", "8", "Target number of ISOs to mount at once", "", nullptr, 1,
		128},
	{"thread_cap_for_umount", "8", "Target number of ISOs to unmount at once", "", nullptr, 1,
		128},
	{"thread_cap_for_cp_mv", "4", "Target number of files to copy or move at once", "", nullptr, 1,
		128},
	{"thread_cap_for_rm", "8", "Target number of files to delete at once", "", nullptr, 1, 128},
	{"thread_cap_for_convert2iso", "4", "Target number of images to convert to ISO at once", "", nullptr,
		1, 128},
	{"thread_cap_for_database_cleanup", "4",
		"Maximum threads for checking ISO DB entries", "", nullptr, 1, 128},
	{"thread_cap_for_list_sorting", "2", "Maximum threads normally shared by all lists being sorted", "",
		nullptr, 1, 64},
	{"thread_cap_for_list_filtering", "2", "Maximum threads for filtering a list",
		"", nullptr, 1, 64},
};

namespace {
	/** @brief Write every byte and detect deferred I/O failures before publication. */
	bool writeConfigBytes(int fd, std::string_view bytes) {
		while (!bytes.empty()) {
			const auto count = posix::write(fd, bytes.data(), bytes.size());
			if (count < 0 && posix::error() == posix::kEINTR) {
				continue;
			}
			if (count <= 0) {
				return false;
			}
			bytes.remove_prefix(count);
		}
		return posix::fsync(fd) == 0;
	}

	/**
	 * @brief Security: 08 — Check the configuration path before resolving its destination.
	 *
	 * Root rejects symlinks through GlobalState::safeStatePath(). For ordinary
	 * users an existing symlink may still resolve to a writable regular file.
	 * Copy its owner and permission bits to the temporary file before replacement.
	 */
	bool publishConfig(const fs::path& path, std::string_view bytes) {
		std::error_code ec;
		if (!GlobalState::safeStatePath(path)) {
			return false;
		}
		auto target = fs::canonical(path, ec);
		const bool existing = !ec;
		posix::Stat info{};
		if (existing) {
			if (posix::stat(target.c_str(), &info) != 0 || !posix::isRegular(info.st_mode) ||
				posix::access(target.c_str(), posix::kW_OK) != 0) {
				return false;
			}
		} else {
			if (ec != std::errc::no_such_file_or_directory ||
				fs::symlink_status(path, ec).type() != fs::file_type::not_found) {
				return false;
			}
			target = path;
		}
		auto temp = (target.parent_path() / ".isocmd-config-XXXXXX").string();
		const int fd = posix::mkstemp(temp.data());
		if (fd < 0) {
			return false;
		}
		const bool ready = !existing ||
			(posix::fchown(fd, info.st_uid, info.st_gid) == 0 && posix::fchmod(fd, info.st_mode & 0777) == 0);
		const bool written = ready && writeConfigBytes(fd, bytes);
		const bool closed = posix::close(fd) == 0;
		if (!written || !closed || std::rename(temp.c_str(), target.c_str()) != 0) {
			posix::unlink(temp.c_str());
			return false;
		}
		return true;
	}
} // namespace

/** @brief Serialize the canonical settings before creating the replacement file. */
bool writeConfig(const std::string& configPath, const std::map<std::string, std::string>& config) {
	std::ostringstream outFile;
	outFile << "############################################################\n# ISO COMMANDER'S CONFIGURATION FILE                        #\n############################################################\n\n";
	for (const auto& entry : CONFIG_ORDERED_DEFAULTS) {
		if (!entry.section.empty()) {
			outFile << "\n# --- " << entry.section << " ---\n";
		}
		auto it = config.find(entry.key);
		outFile << "# " << entry.comment << "\n" << entry.key << " = " << (it != config.end() ? it->second : entry.defaultValue) << "\n";
	}
	return outFile && publishConfig(configPath, outFile.view());
}

/** @brief Restore defaults for missing or invalid settings. */
static bool repairSettings(std::map<std::string, std::string>& config) {
	bool repaired = false;
	for (const auto& entry : CONFIG_ORDERED_DEFAULTS) {
		auto it = config.find(entry.key);
		if (it != config.end() && entry.validate(it->second)) {
			continue;
		}
		config[entry.key] = entry.defaultValue;
		repaired = true;
	}
	return repaired;
}

/**
 * @brief Read and validate the settings in one pass, checking key order and duplicates.
 *
 * @note Security: 08 — If privileged path validation fails on a cache miss, populate
 * the cache with defaults and skip automatic repair of the file.
 */
void syncCache(const std::string& filePath) {
	if (ConfigCache::matches(filePath)) {
		return;
	}
	std::map<std::string, std::string> config;
	std::size_t count = 0;
	bool rewrite = false;
	bool readable = false;
	if (GlobalState::safeStatePath(filePath)) {
		std::ifstream file(filePath);
		for (std::string line; std::getline(file, line);) {
			line = trim(std::move(line));
			const auto eq = line.find('=');
			if (eq == std::string::npos || line.front() == '#') {
				continue;
			}
			auto key = trim(line.substr(0, eq));
			if (count >= CONFIG_ORDERED_DEFAULTS.size() || CONFIG_ORDERED_DEFAULTS[count].key != key) {
				rewrite = true;
			}
			++count;
			config[key] = trim(line.substr(eq + 1));
		}
		std::error_code ec;
		readable = file.is_open() ? file.eof() && !file.bad() : !fs::exists(filePath, ec) && !ec;
	}
	const bool repaired = repairSettings(config);
	ConfigCache::replace(filePath, std::move(config));
	if ((rewrite || repaired) && readable) {
		writeConfig(filePath, ConfigCache::values());
	}
}

/**
 * @brief Load worker limits and history capacities with defaults for missing or invalid fields.
 */
bool applyThreadCapsAndHistoryLimits(const std::map<std::string, std::string>& configMap, bool resizePool) {
	auto getVal = [&](const std::string& key, std::size_t defaultVal) -> std::size_t {
		auto it = configMap.find(key);
		if (it == configMap.end()) {
			return defaultVal;
		}
		return decimal<unsigned long long>(it->second).value_or(defaultVal);
	};

	const auto combinedCap = getVal("combined_thread_cap", 16);
	if (resizePool && combinedCap != GlobalThreadCaps::MAX_USEFUL_THREADS.load(std::memory_order_relaxed) &&
		!tryResizeStaticThreadPool(combinedCap)) {
		return false;
	}

	GlobalState::MAX_HISTORY_LINES         		 = getVal("folder_path_history_lines",    30);
	GlobalState::MAX_HISTORY_PATTERN_LINES 		 = getVal("filter_history_lines",         15);

	GlobalThreadCaps::MAX_USEFUL_THREADS.store(combinedCap, std::memory_order_relaxed);
	GlobalThreadCaps::MOUNT_THREAD_CAP          = getVal("thread_cap_for_mount",             8);
	GlobalThreadCaps::UMOUNT_THREAD_CAP         = getVal("thread_cap_for_umount",            8);
	GlobalThreadCaps::CPMV_THREAD_CAP           = getVal("thread_cap_for_cp_mv",             4);
	GlobalThreadCaps::RM_THREAD_CAP             = getVal("thread_cap_for_rm",                8);
	GlobalThreadCaps::CONV_THREAD_CAP           = getVal("thread_cap_for_convert2iso",       4);
	GlobalThreadCaps::CLEAN_THREAD_CAP          = getVal("thread_cap_for_database_cleanup",  4);
	GlobalThreadCaps::SORT_THREAD_CAP           = getVal("thread_cap_for_list_sorting",      2);
	GlobalThreadCaps::FILTER_THREAD_CAP         = getVal("thread_cap_for_list_filtering",    2);
	return true;
}

/**
 * Read-only accessors
 */

/**
 * @brief Optimized: Checks if auto_update is enabled using cache.
 */
bool readUserConfigUpdates(const std::string& filePath) {
	syncCache(filePath);
	auto it = ConfigCache::values().find("auto_update");
	return (it != ConfigCache::values().end() && it->second == "on");
}

/**
 * @brief Returns the current interactive USB checksum verification setting.
 */
bool write2usbChecksumEnabled() {
	const auto it = ConfigCache::values().find("checksum_verification");
	return it != ConfigCache::values().end() && it->second == "on";
}

/**
 * @brief Returns whether Windows USB writes should use the kernel page cache (default: on).
 */
bool write2usbBufferedEnabled() {
	const auto it = ConfigCache::values().find("buffered_writes");
	return it == ConfigCache::values().end() || it->second != "off";
}

/**
 * @brief Optimized: Loads pagination setting into the global ITEMS_PER_PAGE via cache.
 */
bool paginationSet(const std::string& filePath) {
	syncCache(filePath);
	const auto* entry = findConfigEntry("pagination");
	const auto it = ConfigCache::values().find("pagination");
	if (!entry || it == ConfigCache::values().end() || !entry->validate(it->second)) {
		return false;
	}
	GlobalState::ITEMS_PER_PAGE = *decimal<int>(it->second);
	return true;
}

/**
 * @brief Main entry point for loading all config settings at app startup.
 * Performs the initial population of the memory cache.
 */
void readUserConfigLists(const std::string& filePath) {
	fs::path configFilePath(filePath);
	if (GlobalState::safeStatePath(configFilePath) && !configFilePath.parent_path().empty() &&
		!fs::exists(configFilePath.parent_path())) {
		fs::create_directories(configFilePath.parent_path());
	}

	syncCache(filePath);

	// Existing configuration mappings
	applyDisplaySettings(ConfigCache::values(), {});
	applyThreadCapsAndHistoryLimits(ConfigCache::values(), false);
}
