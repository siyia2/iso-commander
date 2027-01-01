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
			bool readFailed = false;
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
		state.readFailed = false;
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
	{"auto_import", "off", "Import ISOs from folder history at startup", "Database",
		&ConfigValues::onOff},
	{"capacity", "1", "Maximum ISO database size in MiB (oldest entries removed first)", "", nullptr, 1, 10},

	{"base", "white", "Default state and input color (Tab-complete)", "Appearance",
		&ConfigValues::base},
	{"skin", "white", "Menu and header color (Tab-complete)", "", &ConfigValues::skin},
	{"theme", "original", "List and prompt theme (Tab-complete)", "", &ConfigValues::theme},

	{"filenames_only", "off", "Display only filenames instead of full paths", "Display", &ConfigValues::onOff},
	{"mount_list", "compact", "Display mode for mount operations", "", &ConfigValues::display},
	{"umount_list", "full", "Display mode for unmount operations", "", &ConfigValues::display},
	{"cp_mv_rm_list", "full", "Display mode for file operations", "", &ConfigValues::display},
	{"write2usb_list", "compact", "Display mode for write2usb operations", "", &ConfigValues::display},
	{"convert2iso_lists", "compact", "Display mode for convert2iso operations", "", &ConfigValues::display},
	{"pagination", "25", "Items per page in list view (0 to disable)", "", nullptr, 0, 1000},

	{"folder_path_history_lines", "30",
		"Max unique folder searches to save (0 disables prompt history)", "History", nullptr, 0,
		5000},
	{"filter_history_lines", "15", "Max unique filters to save (0 disables prompt history)", "", nullptr,
		0, 1000},

	{"checksum_verification", "off", "Verify USB write integrity (CRC-64)", "Write2USB",
		&ConfigValues::onOff},
	{"buffered_writes", "on", "Use buffered I/O for Windows ISO writes", "", &ConfigValues::onOff},

	{"combined_thread_cap", "16", "Maximum threads in the shared pool",
		"Threads", nullptr, 1, 256},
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
	/** @brief Read the metadata to preserve only for a writable regular file. */
	bool readWritableConfigMetadata(const fs::path& target, posix::Stat& info) {
		return posix::stat(target.c_str(), &info) == 0 && posix::isRegular(info.st_mode) &&
			posix::access(target.c_str(), posix::kW_OK) == 0;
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
			if (!readWritableConfigMetadata(target, info)) {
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
		const bool written = ready && posix::writeAll(fd, bytes.data(), bytes.size()) && posix::fsync(fd) == 0;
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
	// Never persist fallback values over settings we could not read completely.
	if (ConfigCache::matches(configPath) && ConfigCache::state.readFailed) {
		return false;
	}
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

/** @brief Recover capacity from the serialized database size without reading its contents. */
static std::string recoveredCapacity(const ConfigEntry& entry) {
	const auto& path = GlobalState::databaseFilePath;
	std::error_code ec;
	if (!GlobalState::safeStatePath(path) || !fs::is_regular_file(path, ec)) {
		return entry.defaultValue;
	}
	const auto bytes = fs::file_size(path, ec);
	if (ec) {
		return entry.defaultValue;
	}
	constexpr std::uintmax_t mib = 1024 * 1024;
	const auto rounded = bytes / mib + (bytes % mib != 0);
	return std::to_string(std::clamp(rounded, static_cast<std::uintmax_t>(entry.minValue),
		static_cast<std::uintmax_t>(entry.maxValue)));
}

/** @brief Restore defaults for missing or invalid settings. */
static bool repairSettings(std::map<std::string, std::string>& config) {
	bool repaired = false;
	auto migrate = [&](const char* oldKey, const char* newKey) {
		if (auto legacy = config.find(oldKey); legacy != config.end()) {
			config.try_emplace(newKey, legacy->second);
			config.erase(legacy);
			repaired = true;
		}
	};
	migrate("startup_import", "auto_import");
	migrate("auto_update", "auto_import");
	migrate("limit", "capacity");
	migrate("database_limit", "capacity");
	migrate("database_limit_mib", "capacity");
	for (const auto& entry : CONFIG_ORDERED_DEFAULTS) {
		auto it = config.find(entry.key);
		if (it != config.end() && entry.validate(it->second)) {
			continue;
		}
		// Preserve the intent of a capacity accepted by v8.0.153, clamping it
		// to the new ceiling rather than recovering from the current file size.
		if (entry.key == "capacity" && it != config.end() && isNum(it->second, entry.maxValue + 1, 64)) {
			it->second = std::to_string(entry.maxValue);
		} else {
			config[entry.key] = entry.key == "capacity" ? recoveredCapacity(entry) : entry.defaultValue;
		}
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
		readable = file.is_open() ? file.eof() && !file.bad()
			: fs::symlink_status(filePath, ec).type() == fs::file_type::not_found &&
				ec == std::errc::no_such_file_or_directory;
	}
	const bool repaired = repairSettings(config);
	ConfigCache::replace(filePath, std::move(config));
	ConfigCache::state.readFailed = !readable;
	if ((rewrite || repaired) && readable) {
		writeConfig(filePath, ConfigCache::values());
	}
}

void applyDatabaseLimit(const std::map<std::string, std::string>& cache) {
	if (ConfigCache::state.readFailed) {
		GlobalState::maxDatabaseSize.store(0, std::memory_order_relaxed);
		return;
	}
	const auto it = cache.find("capacity");
	const auto* entry = findConfigEntry("capacity");
	const auto mib = it != cache.end() && entry && entry->validate(it->second)
		? *decimal<std::size_t>(it->second) : 1;
	GlobalState::maxDatabaseSize.store(mib * 1024 * 1024, std::memory_order_relaxed);
}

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

bool readUserConfigUpdates(const std::string& filePath) {
	syncCache(filePath);
	auto it = ConfigCache::values().find("auto_import");
	return (it != ConfigCache::values().end() && it->second == "on");
}

bool write2usbChecksumEnabled() {
	const auto it = ConfigCache::values().find("checksum_verification");
	return it != ConfigCache::values().end() && it->second == "on";
}

bool write2usbBufferedEnabled() {
	const auto it = ConfigCache::values().find("buffered_writes");
	return it == ConfigCache::values().end() || it->second != "off";
}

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

void readUserConfigLists(const std::string& filePath) {
	fs::path configFilePath(filePath);
	if (GlobalState::safeStatePath(configFilePath) && !configFilePath.parent_path().empty()) {
		std::error_code ec;
		if (!fs::exists(configFilePath.parent_path(), ec) && !ec) {
			fs::create_directories(configFilePath.parent_path(), ec);
		}
	}

	syncCache(filePath);

	// Existing configuration mappings
	applyDisplaySettings(ConfigCache::values(), {});
	applyDatabaseLimit(ConfigCache::values());
	applyThreadCapsAndHistoryLimits(ConfigCache::values(), false);
}
