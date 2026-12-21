// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file applyConfig.cpp
 * @brief Validation and application of configuration values.
 */

// Applies configuration values to the active application settings.

module isocmd.settings.settings;

import std;
import isocmd.platform.posix;

import isocmd.ui.display.listDisplayState;
import isocmd.ui.display.themes;

// Shared by initial configuration loading and incremental settings changes.
/**
 * @brief Apply the requested display setting or refresh all display preferences.
 */
void applyDisplaySettings(const std::map<std::string, std::string>& cache, const std::string& onlyKey) {

	auto value = [&](const char* key) -> const std::string* {
		if (!onlyKey.empty() && onlyKey != key) return nullptr;
		auto it = cache.find(key);
		return it == cache.end() ? nullptr : &it->second;
	};
	auto toggle = [&](const char* key, bool& flag, std::string_view enabled = "full") {
		if (auto v = value(key))
			flag = *v == enabled;
	};
	toggle("mount_list", displayConfig::toggleFullListMount);
	toggle("umount_list", displayConfig::toggleFullListUmount);
	toggle("cp_mv_rm_list", displayConfig::toggleFullListCpMvRm);
	toggle("write2usb_list", displayConfig::toggleFullListWrite2usb);
	toggle("convert2iso_lists", displayConfig::toggleFullListConvert2iso);
	toggle("filenames_only", displayConfig::toggleNamesOnly, "on");
	if (auto v = value("skin")) {
		skin = *v;
		color = updateSkinColor();
	}
	if (auto v = value("theme"))
		globalTheme = *v;
	if (auto v = value("base")) {
		UI::Palette::defaultColor = *v;
		UI::Palette::updateDefaultColors();
	}

}

/**
 * @brief Report the configuration path that could not be accessed.
 */
void printConfigError(const std::string& configPath) {

	auto [label, accent, warning, error, reset, path, highlight, data, str] = resolveOptionsTheme();
	std::cerr << "\n" << error
	          << "Error: Unable to access configuration file: "
	          << warning << "'" << configPath << "'"
	          << error << ".\033[J\n" << reset;

}

/**
 * @brief Writes the global configuration cache to disk and reports errors on failure.
 *
 * @param configPath Destination configuration file path.
 * @return `true` if the configuration was written; `false` otherwise.
 */
bool flushCache(const std::string& configPath) {

	if (writeConfig(configPath, configCache.values())) return true;
	printConfigError(configPath);
	return false;

}

static void applyPagination(const std::map<std::string, std::string>& cache) {
	if (auto it = cache.find("pagination"); it != cache.end()) {
		const auto* text = it->second.c_str();
		char* end = nullptr;
		const int saved = std::exchange(posix::error(), 0);
		const auto value = std::strtoul(text, &end, 10);
		const int error = std::exchange(posix::error(), saved);
		if (text != end && error != posix::kERANGE)
			GlobalState::ITEMS_PER_PAGE = value;
	}
}

/**
 * @brief Propagates cached configuration values to live runtime state and UI settings.
 *
 * @param cache Configuration key-value map to read values from.
 * @param onlyKey Optional setting key to apply selectively; empty applies all settings.
 */
void applyConfigEffects(const std::map<std::string, std::string>& cache,
	const std::string& onlyKey) {

	static const std::unordered_set<std::string> nonThreadKeys = {
		"mount_list", "umount_list", "cp_mv_rm_list", "write2usb_list",
		"convert2iso_lists", "filenames_only", "skin", "theme", "base",
		"pagination", "verify_checksum", "buffered_writes"
	};
	if (onlyKey.empty() || !nonThreadKeys.count(onlyKey)) {
		applyThreadCapsAndHistoryLimits(cache);
	}

	applyDisplaySettings(cache, onlyKey);
	if (onlyKey.empty() || onlyKey == "pagination") {
		applyPagination(cache);
	}
}

/**
 * @brief Finds the default metadata entry matching a configuration key.
 *
 * @param key Configuration key name to look up.
 * @return Pointer to the matching `ConfigEntry` in `CONFIG_ORDERED_DEFAULTS`, or `nullptr` if not found.
 */
const ConfigEntry* findConfigEntry(const std::string& key) {

	for (const auto& e : CONFIG_ORDERED_DEFAULTS) {
		if (e.key == key) return &e;
	}
	return nullptr;

}
