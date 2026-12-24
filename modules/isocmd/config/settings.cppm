// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file settings.cppm
 * @brief Configuration definitions, validation and interactive settings.
 */

export module isocmd.config.settings;

import std;

export {
	/**
	 * DATA STRUCTURES
	 */

	/**
	 * @brief Metadata descriptor for a single configuration setting.
	 *
	 * @struct ConfigEntry
	 *
	 * Enumerated settings carry @c values (the list their validator checks and the
	 * settings editor offers for Tab completion and the "Valid values:" hint);
	 * numeric settings use an inclusive range instead. Completion, validation
	 * and the editor all read these same fields.
	 */
	struct ConfigEntry {
		std::string key;
		std::string defaultValue;
		std::string comment;
		std::string section;
		const std::vector<std::string>* values;
		int minValue = 0;
		int maxValue = 0;

		/**
		 * @brief Test membership in the allowed values or check the inclusive numeric range.
		 */
		bool validate(const std::string& value) const;
	};

	/**
	 * @brief Global storage for configuration state and file system paths.
	 *
	 * The cached path and values share one owner.
	 */
	class ConfigCache {
		std::map<std::string, std::string> values_;
		std::string path_;

	public:
		/** @brief Borrow the current settings without copying the map. */
		const auto& values() const { return values_; }
		/** @brief Check whether a nonempty cache belongs to the requested file. */
		bool matches(const std::string& path) const { return !values_.empty() && path_ == path; }
		/** @brief Install the loaded settings and remember their source path. */
		void replace(const std::string& path, std::map<std::string, std::string> values) {
			values_ = std::move(values);
			path_ = path;
		}
		/** @brief Update one cached value without writing the configuration file. */
		void set(const std::string& key, const std::string& value) { values_[key] = value; }
		/** @brief Invalidate both the settings and their source path. */
		void clear() { values_.clear(); path_.clear(); }
	};

	inline ConfigCache configCache;

	/**
	 * @brief Single definition of every enumerated setting's allowed values.
	 *
	 * @namespace ConfigValues
	 *
	 * Keep each list in alphabetical order: the settings editor prints and
	 * completes them in this order.
	 */
	namespace ConfigValues {
		extern const std::vector<std::string> base;
		extern const std::vector<std::string> skin;
		extern const std::vector<std::string> theme;
		extern const std::vector<std::string> onOff;
		extern const std::vector<std::string> display;
	} // namespace ConfigValues

	/**
	 * VALIDATION HELPERS & UTILITIES
	 */

	/**
	 * @brief Validates that a string represents a plain non-negative integer within [min, max].
	 * Rejects leading zeros, signs, decimals, or any non-digit characters.
	 */
	bool isNum(const std::string& v, int min, int max);

	/**
	 * @brief Removes leading and trailing whitespace from a string.
	 */
	std::string trim(std::string str);

	/**
	 * CONFIGURATION DEFINITIONS
	 * Static list of all supported settings, defaults, and sections.
	 */
	extern const std::vector<ConfigEntry> CONFIG_ORDERED_DEFAULTS;

	/**
	 * @brief CONFIGURATION EFFECTS & PERSISTENCE (apply.cpp, setup.cpp)
	 */
	bool writeConfig(const std::string& configPath, const std::map<std::string, std::string>& config);

	/**
	 * @brief Writes the global configuration cache to disk and reports errors on failure.
	 */
	bool flushCache(const std::string& configPath);

	/**
	 * @brief Propagates cached configuration values to live runtime state and UI settings.
	 */
	void applyConfigEffects(const std::map<std::string, std::string>& cache,
		const std::string& onlyKey = {});

	/**
	 * @brief Load worker limits and history capacities with defaults for missing or invalid fields.
	 */
	void applyThreadCapsAndHistoryLimits(const std::map<std::string, std::string>& configMap);

	/**
	 * @brief Finds the default metadata entry matching a configuration key.
	 */
	const ConfigEntry* findConfigEntry(std::string_view key);

	/**
	 * Reads the live settings cache; defaults to disabled when absent.
	 */
	/**
	 * @brief Returns the current interactive USB checksum verification setting.
	 */
	bool write2usbChecksumEnabled();
	/**
	 * Defaults to enabled unless explicitly disabled.
	 */
	/**
	 * @brief Returns whether Windows USB writes should use the kernel page cache (default: on).
	 */
	bool write2usbBufferedEnabled();

	/**
	 * @brief INTERACTIVE EDITOR DECLARATIONS (settingsEditor.cpp & related UI/input helpers)
	 */
	void syncCache(const std::string& filePath);

	/**
	 * @brief Run the settings list and batch editing workflow.
	 */
	void interactiveConfigEditor(const std::string& configPath);

	/**
	 * Applies configuration key-pairs to the running state
	 */
	/**
	 * @brief Load the cached automatic import preference.
	 */
	bool readUserConfigUpdates(const std::string& filePath);

	/**
	 * Returns a map of all valid config entries
	 */
	/**
	 * @brief Main entry point for loading all config settings at app startup.
	 */
	std::map<std::string, std::string> readUserConfigLists(const std::string& filePath);

	/**
	 * Specific check for UI pagination status
	 */
	/**
	 * @brief Validate and apply the configured page size.
	 */
	bool paginationSet(const std::string& filePath);
}

/**
 * @brief Apply the requested display setting or refresh all display preferences.
 */
void applyDisplaySettings(const std::map<std::string, std::string>& cache, const std::string& onlyKey);
