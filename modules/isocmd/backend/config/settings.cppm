// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file settings.cppm
 * @brief Configuration definitions, validation and persistence.
 */

export module isocmd.backend.config.settings;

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

	/** @brief Access the configuration cache owned by setup.cpp. */
	namespace ConfigCache {
		/** @brief Borrow the current settings without copying the map. */
		const std::map<std::string, std::string>& values();

		/** @brief Check whether a nonempty cache belongs to the requested file. */
		bool matches(const std::string& path);

		/** @brief Move the supplied settings into the cache and remember their source path. */
		void replace(const std::string& path, std::map<std::string, std::string>&& values);

		/** @brief Update one cached value without writing the configuration file. */
		void set(const std::string& key, const std::string& value);

		/** @brief Invalidate both the settings and their source path. */
		void clear();
	} // namespace ConfigCache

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
	 * @brief Canonical setting order, defaults and section headings used for serialization.
	 */
	extern const std::vector<ConfigEntry> CONFIG_ORDERED_DEFAULTS;

	/**
	 * @brief Write known settings in canonical order, filling missing keys from defaults.
	 *
	 * Preserve the owner and access bits of an existing writable target.
	 * @return True only after the temporary file is synced, closed and renamed.
	 */
	bool writeConfig(const std::string& configPath, const std::map<std::string, std::string>& config);

	/** @brief Configuration persistence failure category. */
	enum class ConfigError { AccessFailed };

	/** @brief Structured configuration persistence diagnostic. */
	struct ConfigDiagnostic {
		ConfigError error;
		std::string path;
	};

	/** @brief Persist cached settings and return a diagnostic on failure. */
	std::optional<ConfigDiagnostic> flushCache(const std::string& configPath);

	/**
	 * @brief Apply runtime settings from the cache without writing the file.
	 *
	 * An empty @p onlyKey refreshes all settings. A display-only change
	 * bypasses pool resizing. A failed resize stops the update before
	 * display and pagination changes are applied.
	 */
	bool applyConfigEffects(const std::map<std::string, std::string>& cache,
		const std::string& onlyKey = {});

	/**
	 * @brief Apply worker limits and history capacities from the supplied settings.
	 * @return False if a requested pool resize fails. In that case the
	 * published limits and history capacities retain their previous values.
	 */
	bool applyThreadCapsAndHistoryLimits(const std::map<std::string, std::string>& configMap,
		bool resizePool);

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
	 * @brief Refresh the configuration cache from disk.
	 */
	void syncCache(const std::string& filePath);


	/**
	 * Applies configuration key-pairs to the running state
	 */
	/**
	 * @brief Load the cached automatic import preference.
	 */
	bool readUserConfigUpdates(const std::string& filePath);

	/** @brief Populate the startup cache and apply display settings and runtime limits. */
	void readUserConfigLists(const std::string& filePath);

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

/** @brief Publish the validated MiB setting for subsequent database writes. */
void applyDatabaseLimit(const std::map<std::string, std::string>& cache);
