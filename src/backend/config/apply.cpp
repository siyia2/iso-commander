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

std::optional<ConfigDiagnostic> flushCache(const std::string& configPath) {
	if (writeConfig(configPath, ConfigCache::values())) {
		return std::nullopt;
	}
	return ConfigDiagnostic{ConfigError::AccessFailed, configPath};
}

bool applyConfigEffects(const std::map<std::string, std::string>& cache,
	const std::string& onlyKey) {
	static constexpr std::string_view nonThreadKeys[] = {
		"mount_list", "umount_list", "cp_mv_rm_list", "write2usb_list",
		"convert2iso_lists", "filenames_only", "skin", "theme", "base",
		"auto_import", "database_limit", "pagination", "checksum_verification", "buffered_writes"
	};
	if (onlyKey.empty() || std::ranges::find(nonThreadKeys, onlyKey) == std::end(nonThreadKeys)) {
		if (!applyThreadCapsAndHistoryLimits(cache, true)) {
			return false;
		}
	}

	if (onlyKey.empty() || onlyKey == "database_limit") {
		applyDatabaseLimit(cache);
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

const ConfigEntry* findConfigEntry(std::string_view key) {
	for (const auto& e : CONFIG_ORDERED_DEFAULTS) {
		if (e.key == key) {
			return &e;
		}
	}
	return nullptr;
}
