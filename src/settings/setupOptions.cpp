// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file setupOptions.cpp
 * @brief Configuration file setup and option loading.
 */

module isocmd.settings.settings;

import std;
import isocmd.core.paths;
import isocmd.core.threadCaps;
import isocmd.settings.paginationState;

namespace fs = std::filesystem;

namespace ConfigValues {
	extern const std::vector<std::string> base    = {"ash", "black", "charcoal", "gray", "silver", "steel", "white"};
	extern const std::vector<std::string> skin    = {"amber", "black", "cyan", "gray", "green", "purple", "rose", "white"};
	extern const std::vector<std::string> theme   = {"classic", "crimson", "dracula", "forest", "high_contrast",
		"midnight", "mono", "neon", "ocean", "original", "paper",
		"retro", "sakura", "sunset", "tokyo"};
	extern const std::vector<std::string> onOff   = {"off", "on"};
	extern const std::vector<std::string> display = {"compact", "full"};
}

// Unsigned decimal only. Reject signs, spaces, trailing bytes and leading zeros.
/**
 * @brief Parse an unsigned decimal string without signs, padding or trailing characters.
 */
template <class Integer> static std::optional<Integer> decimal(std::string_view text) {

	if (text.empty() || text.front() == '-' || (text.size() > 1 && text.front() == '0'))
		return std::nullopt;
	Integer n{};
	const auto end = text.data() + text.size();
	const auto [ptr, ec] = std::from_chars(text.data(), end, n);
	if (ec != std::errc{} || ptr != end) return std::nullopt;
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

	if (str.empty()) return str;
	str.erase(0, str.find_first_not_of(" \t"));
	std::size_t last = str.find_last_not_of(" \t");
	if (last != std::string::npos) str.erase(last + 1);
	return str;

}

// Key, default, help, section, permitted values or numeric bounds.
extern const std::vector<ConfigEntry> CONFIG_ORDERED_DEFAULTS = {
	{"base", "white", "Default state and input color (Tab-complete)", "Appearance Settings",
		&ConfigValues::base},
	{"skin", "white", "Menu and header color (Tab-complete)", "", &ConfigValues::skin},
	{"theme", "original", "List and prompt theme (Tab-complete)", "", &ConfigValues::theme},

	{"auto_update", "off", "Refresh ISO DB on startup using FolderPath history", "General Settings",
		&ConfigValues::onOff},
	{"filenames_only", "off", "Display only filenames instead of full paths", "", &ConfigValues::onOff},
	{"pagination", "25", "Items per page in list view (0 to disable)", "", nullptr, 0, 1000},

	{"verify_checksum", "off", "Verify data integrity after writing to USB (CRC-64)", "Write2USB Settings",
		&ConfigValues::onOff},
	{"buffered_writes", "on", "Use buffered I/O for Windows ISO writes", "", &ConfigValues::onOff},

	{"folder_path_history_lines", "30",
		"Max unique searched FolderPaths to persist in history (0 to disable)", "History Settings", nullptr, 0,
		5000},
	{"filter_history_lines", "15", "Max unique FilterTerms to persist in history (0 to disable)", "", nullptr,
		0, 1000},

	{"mount_list", "compact", "Display mode for mount operations", "Display Modes", &ConfigValues::display},
	{"umount_list", "full", "Display mode for unmount operations", "", &ConfigValues::display},
	{"cp_mv_rm_list", "full", "Display mode for file operations", "", &ConfigValues::display},
	{"write2usb_list", "compact", "Display mode for write2usb operations", "", &ConfigValues::display},
	{"convert2iso_lists", "compact", "Display mode for convert2iso operations", "", &ConfigValues::display},

	{"combined_thread_cap", "16", "Global thread pool size limit (requires restart to apply)",
		"Thread Configuration", nullptr, 1, 256},
	{"thread_cap_for_mount", "8", "Max concurrent mounting tasks within the global pool", "", nullptr, 1,
		128},
	{"thread_cap_for_umount", "8", "Max concurrent unmounting tasks within the global pool", "", nullptr, 1,
		128},
	{"thread_cap_for_cp_mv", "4", "Max concurrent copy/move tasks within the global pool", "", nullptr, 1,
		128},
	{"thread_cap_for_rm", "8", "Max concurrent removal tasks within the global pool", "", nullptr, 1, 128},
	{"thread_cap_for_convert2iso", "4", "Max concurrent ISO conversions within the global pool", "", nullptr,
		1, 128},
	{"thread_cap_for_database_cleanup", "4",
		"Max concurrent threads for ISO DB cleanup within the global pool", "", nullptr, 1, 128},
	{"thread_cap_for_list_sorting", "2", "Max concurrent threads for list sorting within the global pool", "",
		nullptr, 1, 64},
	{"thread_cap_for_list_filtering", "2", "Max concurrent threads for list filtering within the global pool",
		"", nullptr, 1, 64},
};

// ---------------------------------------------------------------------------
// Core Config I/O
// ---------------------------------------------------------------------------

/**
 * @brief Logic to write the current configuration state back to disk.
 */
bool writeConfig(const std::string& configPath, const std::map<std::string, std::string>& config) {

	std::ofstream outFile(configPath);
	if (!outFile) return false;

	outFile << "############################################################\n# ISO COMMANDER'S CONFIGURATION FILE                        #\n############################################################\n\n";
	for (const auto& entry : CONFIG_ORDERED_DEFAULTS) {
		if (!entry.section.empty()) outFile << "\n# --- " << entry.section << " ---\n";
		auto it = config.find(entry.key);
		outFile << "# " << entry.comment << "\n" << entry.key << " = " << (it != config.end() ? it->second : entry.defaultValue) << "\n";
	}
	return true;

}

/**
 * @brief Read and validate the settings in one pass, checking key order and duplicates.
 */
void syncCache(const std::string& filePath) {
	using namespace ConfigCaches;
	if (!g_configCache.empty() && g_cachedPath == filePath) return;
	std::map<std::string, std::string> config;
	std::size_t count = 0;
	bool rewrite = false;
	{
		std::ifstream file(filePath);
		for (std::string line; std::getline(file, line);) {
			line = trim(std::move(line));
			const auto eq = line.find('=');
			if (eq == std::string::npos || line.front() == '#') continue;
			auto key = trim(line.substr(0, eq));
			if (count >= CONFIG_ORDERED_DEFAULTS.size() || CONFIG_ORDERED_DEFAULTS[count].key != key)
				rewrite = true;
			++count;
			config[key] = trim(line.substr(eq + 1));
		}
	}
	for (const auto& entry : CONFIG_ORDERED_DEFAULTS) {
		auto it = config.find(entry.key);
		if (it != config.end() && entry.validate(it->second)) continue;
		config[entry.key] = entry.defaultValue;
		rewrite = true;
	}
	g_configCache = std::move(config);
	if (rewrite)
		writeConfig(filePath, g_configCache);
	g_cachedPath = filePath;
}

/**
 * @brief Load worker limits and history capacities with defaults for missing or invalid fields.
 */
void applyThreadCapsAndHistoryLimits(const std::map<std::string, std::string>& configMap) {

	auto getVal = [&](const std::string& key, std::size_t defaultVal) -> std::size_t {

		auto it = configMap.find(key);
		if (it == configMap.end()) return defaultVal;
		return decimal<unsigned long long>(it->second).value_or(defaultVal);
	};

	GlobalState::MAX_HISTORY_LINES         		 = getVal("folder_path_history_lines",    30);
	GlobalState::MAX_HISTORY_PATTERN_LINES 		 = getVal("filter_history_lines",         15);

	GlobalThreadCaps::MAX_USEFUL_THREADS        = getVal("combined_thread_cap",               16);
	GlobalThreadCaps::MOUNT_THREAD_CAP          = getVal("thread_cap_for_mount",             8);
	GlobalThreadCaps::UMOUNT_THREAD_CAP         = getVal("thread_cap_for_umount",            8);
	GlobalThreadCaps::CPMV_THREAD_CAP           = getVal("thread_cap_for_cp_mv",             4);
	GlobalThreadCaps::RM_THREAD_CAP             = getVal("thread_cap_for_rm",                8);
	GlobalThreadCaps::CONV_THREAD_CAP           = getVal("thread_cap_for_convert2iso",       4);
	GlobalThreadCaps::CLEAN_THREAD_CAP          = getVal("thread_cap_for_database_cleanup",  4);
	GlobalThreadCaps::SORT_THREAD_CAP           = getVal("thread_cap_for_list_sorting",      2);
	GlobalThreadCaps::FILTER_THREAD_CAP         = getVal("thread_cap_for_list_filtering",    2);

}

// ---------------------------------------------------------------------------
// Read-only accessors
// ---------------------------------------------------------------------------

/**
 * @brief Optimized: Checks if auto_update is enabled using cache.
 */
bool readUserConfigUpdates(const std::string& filePath) {

	syncCache(filePath);
	auto it = ConfigCaches::g_configCache.find("auto_update");
	return (it != ConfigCaches::g_configCache.end() && it->second == "on");

}

/**
 * @brief Returns the current interactive USB checksum verification setting.
 */
bool write2usbChecksumEnabled() {

	const auto it = ConfigCaches::g_configCache.find("verify_checksum");
	return it != ConfigCaches::g_configCache.end() && it->second == "on";

}

/**
 * @brief Returns whether Windows USB writes should use the kernel page cache (default: on).
 */
bool write2usbBufferedEnabled() {

	const auto it = ConfigCaches::g_configCache.find("buffered_writes");
	return it == ConfigCaches::g_configCache.end() || it->second != "off";

}

/**
 * @brief Optimized: Loads pagination setting into the global ITEMS_PER_PAGE via cache.
 */
bool paginationSet(const std::string& filePath) {

	syncCache(filePath);
	const auto* entry = findConfigEntry("pagination");
	const auto it = ConfigCaches::g_configCache.find("pagination");
	if (!entry || it == ConfigCaches::g_configCache.end() || !entry->validate(it->second))
		return false;
	GlobalState::ITEMS_PER_PAGE = *decimal<int>(it->second);
	return true;
}

/**
 * @brief Main entry point for loading all config settings at app startup.
 * Performs the initial population of the memory cache.
 */
std::map<std::string, std::string> readUserConfigLists(const std::string& filePath) {

	fs::path configFilePath(filePath);
	if (!fs::exists(configFilePath.parent_path()) && !configFilePath.parent_path().empty())
		fs::create_directories(configFilePath.parent_path());

	syncCache(filePath);

	// Existing configuration mappings
	applyDisplaySettings(ConfigCaches::g_configCache, {});
	applyThreadCapsAndHistoryLimits(ConfigCaches::g_configCache);

	return ConfigCaches::g_configCache;

}
