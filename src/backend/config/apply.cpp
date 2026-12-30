// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file apply.cpp
 * @brief Validation and application of configuration values.
 */

/**
 * Applies configuration values to the active application settings.
 */

module isocmd.backend.config.settings;

import std;

import isocmd.backend.config.display;

/**
 * Shared by initial configuration loading and incremental settings changes.
 */
/**
 * @brief Apply the requested display setting or refresh all display preferences.
 */
void applyDisplaySettings(const std::map<std::string, std::string>& cache, const std::string& onlyKey) {
	auto value = [&](const char* key) -> const std::string* {
		if (!onlyKey.empty() && onlyKey != key) {
			return nullptr;
		}
		auto it = cache.find(key);
		return it == cache.end() ? nullptr : &it->second;
	};
	auto toggle = [&](const char* key, bool& flag, std::string_view enabled = "full") {
		if (auto v = value(key)) {
			flag = *v == enabled;
		}
	};
	toggle("mount_list", displayConfig::toggleFullListMount);
	toggle("umount_list", displayConfig::toggleFullListUmount);
	toggle("cp_mv_rm_list", displayConfig::toggleFullListCpMvRm);
	toggle("write2usb_list", displayConfig::toggleFullListWrite2usb);
	toggle("convert2iso_lists", displayConfig::toggleFullListConvert2iso);
	toggle("filenames_only", displayConfig::toggleNamesOnly, "on");
}

/** @brief Persist cached settings and return a diagnostic on failure. */
std::optional<ConfigDiagnostic> flushCache(const std::string& configPath) {
	if (writeConfig(configPath, ConfigCache::values())) {
		return std::nullopt;
	}
	return ConfigDiagnostic{ConfigError::AccessFailed, configPath};
}

/**
 * @brief Propagates cached configuration values to live runtime state and UI settings.
 *
 * @param cache Configuration key-value map to read values from.
 * @param onlyKey Optional setting key to apply selectively; empty applies all settings.
 * @return False if the live pool could not be resized; no effects are applied.
 */
bool applyConfigEffects(const std::map<std::string, std::string>& cache,
	const std::string& onlyKey) {
	static constexpr std::string_view nonThreadKeys[] = {
		"mount_list", "umount_list", "cp_mv_rm_list", "write2usb_list",
		"convert2iso_lists", "filenames_only", "skin", "theme", "base",
		"pagination", "checksum_verification", "buffered_writes"
	};
	if (onlyKey.empty() || std::ranges::find(nonThreadKeys, onlyKey) == std::end(nonThreadKeys)) {
		if (!applyThreadCapsAndHistoryLimits(cache, true)) {
			return false;
		}
	}

	applyDisplaySettings(cache, onlyKey);
	if (onlyKey.empty() || onlyKey == "pagination") {
		if (auto it = cache.find("pagination"); it != cache.end()) {
			try {
				GlobalState::ITEMS_PER_PAGE = std::stoul(it->second);
			} catch (...) {
			}
		}
	}
	return true;
}

/**
 * @brief Finds the default metadata entry matching a configuration key.
 *
 * @param key Configuration key name to look up.
 * @return Pointer to the matching `ConfigEntry` in `CONFIG_ORDERED_DEFAULTS`, or `nullptr` if not found.
 */
const ConfigEntry* findConfigEntry(std::string_view key) {
	for (const auto& e : CONFIG_ORDERED_DEFAULTS) {
		if (e.key == key) {
			return &e;
		}
	}
	return nullptr;
}
