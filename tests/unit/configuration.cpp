// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file configuration.cpp
 * @brief Checks configuration defaults, validation, repair, ordering and persistence.
 */

#include "../common/testHarness.h"

import isocmd.backend.config.settings;
import isocmd.backend.config.display;
import isocmd.backend.config.paths;
import isocmd.backend.threadpool.threadCaps;
import isocmd.backend.threadpool.threadpool;
import isocmd.frontend.util.display.diagnostics;

namespace isocmd_tests {
	/**
	 * @brief Validate default settings, numeric limits and accepted enumeration values.
	 */
	static void validateConfigDefaults() {
		CHECK(isNum("0", 0, 10) && isNum("10", 0, 10));
		for (const std::string bad : {"", "00", "01", "-1", "+1", "1.0", " 1", "1 ", "11", "999999999999999999999"}) {
			CHECK(!isNum(bad, 0, 10));
		}
		CHECK(trim(" \t test \t") == "test");
		std::unordered_set<std::string> keys;
		for (const auto& entry : CONFIG_ORDERED_DEFAULTS) {
			CHECK(keys.insert(entry.key).second);
			CHECK(entry.validate(entry.defaultValue));
		}
		const auto* limit = findConfigEntry("capacity");
		CHECK(limit && limit->defaultValue == "1");
		CHECK(limit->validate("1") && limit->validate("10"));
		CHECK(!limit->validate("0") && !limit->validate("11") && !limit->validate("64"));
		const auto* checksum = findConfigEntry("checksum_verification");
		CHECK(checksum && checksum->defaultValue == "off");
		CHECK(checksum->validate("on") && checksum->validate("off"));
		CHECK(!checksum->validate("yes") && !checksum->validate(""));
		const auto* buffered = findConfigEntry("buffered_writes");
		CHECK(buffered && buffered->defaultValue == "on");
		CHECK(buffered->validate("on") && buffered->validate("off"));
		CHECK(!buffered->validate("yes") && !buffered->validate(""));
	}

	/**
	 * @brief Check that USB and filename display options appear in the intended sections.
	 */
	static void verifySettingsSections() {
		std::string section;
		std::vector<std::string> usbKeys, sections;
		for (const auto& entry : CONFIG_ORDERED_DEFAULTS) {
			if (!entry.section.empty()) {
				section = entry.section;
				sections.push_back(section);
			}
			if (section == "Write2USB") {
				usbKeys.push_back(entry.key);
			}
			if (entry.key == "capacity" || entry.key == "auto_import") {
				CHECK(section == "Database");
			}
			if (entry.key == "pagination" || entry.key == "write2usb_list" || entry.key == "filenames_only") {
				CHECK(section == "Display");
			}
		}
		CHECK(sections == std::vector<std::string>{"Database", "Appearance", "Display", "History", "Write2USB", "Threads"});
		CHECK(usbKeys == std::vector<std::string>{"checksum_verification", "buffered_writes"});
	}

	/**
	 * @brief Verify that invalid and missing settings are repaired without losing valid entries.
	 */
	static void verifyConfigRepair(const std::string& file) {
		{ std::ofstream out(file); out << "pagination = 000\nauto_update = on\ndatabase_limit = 65\ntheme = invalid\n"; }
		syncCache(file);
		CHECK(ConfigCache::values().at("pagination") == "25");
		CHECK(readUserConfigUpdates(file));
		CHECK(!ConfigCache::values().contains("auto_update"));
		CHECK(ConfigCache::values().at("capacity") == "1");
		CHECK(readFile(file).contains("auto_import = on\n"));
		CHECK(ConfigCache::values().at("theme") == "original");
		CHECK(ConfigCache::values().at("checksum_verification") == "off");
		CHECK(!write2usbChecksumEnabled());
		CHECK(ConfigCache::values().at("buffered_writes") == "on");
		CHECK(write2usbBufferedEnabled());
		for (const auto& e : CONFIG_ORDERED_DEFAULTS) {
			CHECK(e.validate(ConfigCache::values().at(e.key)));
		}
		CHECK(paginationSet(file));
		CHECK(GlobalState::ITEMS_PER_PAGE == 25);
	}

	/**
	 * @brief Compare persisted keys with the canonical configuration order.
	 */
	static void verifyConfigOrder(const std::string& file) {
		std::ifstream in(file);
		std::string line;
		std::vector<std::string> diskKeys;
		while (std::getline(in, line)) {
			if (!line.empty() && line[0] != '#' && line.find('=') != std::string::npos) {
				diskKeys.push_back(trim(line.substr(0, line.find('='))));
			}
		}
		CHECK(diskKeys.size() == CONFIG_ORDERED_DEFAULTS.size());
		for (std::size_t i = 0; i < diskKeys.size(); ++i) {
			CHECK(diskKeys[i] == CONFIG_ORDERED_DEFAULTS[i].key);
		}
		in.close();
	}

	/**
	 * @brief Reload the saved USB options and verify invalid values fall back to defaults.
	 */
	static void verifyUsbSettingsPersistence(const std::string& file) {
		ConfigCache::set("checksum_verification", "on");
		ConfigCache::set("buffered_writes", "off");
		CHECK(write2usbChecksumEnabled());
		CHECK(!write2usbBufferedEnabled());
		CHECK(writeConfig(file, ConfigCache::values()));
		ConfigCache::clear();
		syncCache(file);
		CHECK(write2usbChecksumEnabled());
		CHECK(ConfigCache::values().at("buffered_writes") == "off");
		CHECK(!write2usbBufferedEnabled());
		ConfigCache::set("checksum_verification", "off");
		CHECK(!write2usbChecksumEnabled());
		ConfigCache::set("checksum_verification", "invalid");
		ConfigCache::set("buffered_writes", "invalid");
		CHECK(writeConfig(file, ConfigCache::values()));
		ConfigCache::clear();
		syncCache(file);
		CHECK(ConfigCache::values().at("checksum_verification") == "off");
		CHECK(!write2usbChecksumEnabled());
		CHECK(ConfigCache::values().at("buffered_writes") == "on");
		CHECK(write2usbBufferedEnabled());
		ConfigCache::clear();
		CHECK(!write2usbChecksumEnabled());
		CHECK(write2usbBufferedEnabled());
	}

	/**
	 * @brief Check last-value precedence for repeated keys and preserve comments on a clean reload.
	 */
	static void verifyDuplicateRepair(const std::string& file) {
		// All required keys are present and individually valid. A repeated
		// key still triggers a rewrite and the final occurrence wins.
		{
			std::ofstream out(file, std::ios::app);
			out << "pagination = 37\n";
		}
		ConfigCache::clear();
		syncCache(file);
		CHECK(ConfigCache::values().at("pagination") == "37");
		verifyConfigOrder(file);
		{
			std::ofstream out(file, std::ios::app);
			out << "auto_update = off\nstartup_import = off\ndatabase_limit_mib = 8\n";
		}
		ConfigCache::clear();
		CHECK(readUserConfigUpdates(file));
		verifyConfigOrder(file);
		// Migrate legacy database limits while preserving an explicit canonical value.
		for (const auto* legacy : {"limit", "database_limit", "database_limit_mib"}) {
			{ std::ofstream out(file); out << legacy << " = 8\n"; }
			ConfigCache::clear();
			CHECK(!readUserConfigUpdates(file));
			CHECK(ConfigCache::values().at("capacity") == "8");
			CHECK(!ConfigCache::values().contains(legacy));
			verifyConfigOrder(file);
		}
		{ std::ofstream out(file); out << "capacity = 4\nlimit = 2\ndatabase_limit = 8\ndatabase_limit_mib = 16\n"; }
		ConfigCache::clear();
		CHECK(!readUserConfigUpdates(file));
		CHECK(ConfigCache::values().at("capacity") == "4");
		verifyConfigOrder(file);
		const auto canonical = readFile(file);
		{
			std::ofstream out(file, std::ios::app);
			out << "# custom note\n";
		}
		ConfigCache::clear();
		syncCache(file);
		CHECK_EQ(readFile(file), canonical + "# custom note\n");
	}

	/** @brief Clamp previously valid limits without rewriting either empty or oversized databases. */
	static void verifyLegacyCapacityMigration(const std::string& file) {
		constexpr std::uintmax_t mib = 1024 * 1024;
		const auto& db = GlobalState::databaseFilePath;
		for (const auto bytes : {std::uintmax_t{0}, 64 * mib}) {
			fs::resize_file(db, bytes);
			for (const auto* setting : {"capacity = 11\n", "capacity = 64\n", "database_limit = 64\n"}) {
				writeFile(file, setting);
				ConfigCache::clear();
				syncCache(file);
				CHECK(applyConfigEffects(ConfigCache::values(), "capacity"));
				CHECK(ConfigCache::values().at("capacity") == "10");
				CHECK(readFile(file).contains("capacity = 10\n"));
				CHECK(GlobalState::maxDatabaseSize == 10 * mib);
				CHECK(fs::file_size(db) == bytes);
			}
		}
	}

	/** @brief Recover missing or invalid capacity without overriding a valid setting. */
	static void verifyCapacityRecovery(const std::string& file) {
		constexpr std::uintmax_t mib = 1024 * 1024;
		const auto& db = GlobalState::databaseFilePath;
		CHECK(!fs::exists(db));
		fs::create_directories(GlobalState::databaseDirectory);
		{ std::ofstream out(db); CHECK(out.good()); }
		for (const auto& [bytes, expected] : std::vector<std::pair<std::uintmax_t, int>>{
			{0, 1}, {mib - 1, 1}, {mib, 1}, {mib + 1, 2}, {2 * mib, 2},
			{2 * mib + 1, 3}, {10 * mib - 1, 10}, {10 * mib, 10},
			{10 * mib + 1, 10}, {64 * mib, 10}}) {
			fs::resize_file(db, bytes);
			for (const auto* setting : {"", "capacity = 0\n", "capacity = 65\n", "capacity = invalid\n"}) {
				fs::remove(file);
				if (*setting) { std::ofstream out(file); out << setting; }
				ConfigCache::clear();
				syncCache(file);
				CHECK(ConfigCache::values().at("capacity") == std::to_string(expected));
				CHECK(readFile(file).contains("capacity = " + std::to_string(expected) + "\n"));
				CHECK(fs::file_size(db) == bytes);
			}
		}
		verifyLegacyCapacityMigration(file);
		for (const auto* setting : {"capacity = 2\n", "database_limit = 2\n"}) {
			{ std::ofstream out(file); out << setting; }
			ConfigCache::clear();
			syncCache(file);
			CHECK(ConfigCache::values().at("capacity") == "2");
		}
		fs::remove(db);
		fs::remove(file);
		ConfigCache::clear();
		syncCache(file);
		CHECK(applyConfigEffects(ConfigCache::values(), "capacity"));
		CHECK(ConfigCache::values().at("capacity") == "1");
		CHECK(GlobalState::maxDatabaseSize == mib);
	}

	/** @brief Apply pool settings immediately to the existing shared pool, including reset. */
	static void verifyLiveThreadCap() {
		auto& pool = getStaticThreadPool();
		const auto original = GlobalThreadCaps::MAX_USEFUL_THREADS.load(std::memory_order_relaxed);
		std::map<std::string, std::string> values{{"combined_thread_cap", "1"}};
		CHECK(applyConfigEffects(values, "combined_thread_cap"));
		CHECK(pool.threadCount() == 1 && GlobalThreadCaps::MAX_USEFUL_THREADS == 1);
		CHECK(pool.enqueue([] { return 7; }).get() == 7);
		values["combined_thread_cap"] = "4";
		CHECK(applyConfigEffects(values, "combined_thread_cap"));
		const auto hardware = std::max(2u, std::thread::hardware_concurrency());
		CHECK(pool.threadCount() == std::min(4u, hardware));
		CHECK(&getStaticThreadPool() == &pool);
		values["combined_thread_cap"] = "0";
		CHECK(!applyConfigEffects(values, "combined_thread_cap"));
		CHECK(pool.threadCount() == std::min(4u, hardware));
		CHECK(GlobalThreadCaps::MAX_USEFUL_THREADS == 4);
		values["combined_thread_cap"] = std::to_string(original);
		CHECK(applyConfigEffects(values));
		CHECK(pool.threadCount() == std::min(original, static_cast<std::size_t>(hardware)));
	}

	/**
	 * @brief Exercise configuration and self-repair.
	 */
	void configuration() {
		validateConfigDefaults();
		verifySettingsSections();
		TempDir tmp;
		const auto file = (tmp.path / "config").string();
		verifyConfigRepair(file);
		verifyDuplicateRepair(file);
		verifyConfigOrder(file);
		CHECK(readFile(file).find("# --- Write2USB ---\n") != std::string::npos);
		const auto alias = tmp.path / "config-link";
		fs::create_symlink(file, alias);
		ReadFd before(file);
		posix::Stat original{}, replaced{};
		CHECK(posix::fstat(before.fd, &original) == 0);
		CHECK(writeConfig(alias.string(), ConfigCache::values()) == (posix::geteuid() != 0));
		CHECK(fs::is_symlink(alias) && posix::stat(file.c_str(), &replaced) == 0);
		CHECK((original.st_ino != replaced.st_ino) == (posix::geteuid() != 0));
		CHECK(original.st_mode == replaced.st_mode);
		const auto saved = readFile(file);
		fs::permissions(file, fs::perms::owner_read);
		CHECK(!writeConfig(file, {{"pagination", "17"}}));
		CHECK_EQ(readFile(file), saved);
		fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
		verifyUsbSettingsPersistence(file);
		verifyLiveThreadCap();
		const auto failure = flushCache(tmp.path.string());
		CHECK(failure && failure->error == ConfigError::AccessFailed);
		CHECK(failure->path == tmp.path.string());
		CHECK(formatConfigDiagnostic(*failure).find("Error: Unable to access configuration file: ") != std::string::npos);
		CHECK(formatConfigDiagnostic(*failure).find(tmp.path.string()) != std::string::npos);
		CHECK(!flushCache(file));
		verifyCapacityRecovery(file);
	}
} // namespace isocmd_tests
