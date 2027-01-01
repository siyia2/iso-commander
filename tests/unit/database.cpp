// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file database.cpp
 * @brief Checks database persistence, deduplication and concurrent updates.
 */

#include "../common/testHarness.h"

import isocmd.backend.config.paths;
import isocmd.backend.config.settings;
import isocmd.backend.database.isoList;
import isocmd.backend.infra.cancellation;
import isocmd.backend.database.refresh;
import isocmd.backend.database.storage;

namespace isocmd_tests {
	/**
	 * @brief Verify that the serialized database fits its byte budget.
	 */
	static void testDatabaseByteLimit() {
		CHECK(GlobalState::maxDatabaseSize == 1024 * 1024);
		CHECK(applyConfigEffects({{"capacity", "10"}}, "capacity"));
		CHECK(GlobalState::maxDatabaseSize == 10 * 1024 * 1024);
		// Each synthetic path occupies exactly 1024 serialized bytes, including
		// the newline. The UTF-8 character must count as bytes, not code points.
		std::vector<std::string> paths;
		for (std::size_t i = 0; i < GlobalState::maxDatabaseSize / 1024; ++i) {
			std::string path = "/" + std::to_string(i) + "/β";
			path.append(1023 - path.size() - 4, 'x');
			paths.push_back(path + ".iso");
		}
		CHECK(saveToDatabase(paths).status == DatabaseSaveStatus::Updated);
		CHECK(saveToDatabase({"/a\n/b.iso", "/a\r.iso", std::string("/a\0b", 4)}).status == DatabaseSaveStatus::Unchanged);
		CHECK(fs::file_size(GlobalState::databaseFilePath) == GlobalState::maxDatabaseSize);
		std::vector<std::string> loaded;
		loadFromDatabase(loaded);
		CHECK(loaded == paths);

		// Any additional entry would exceed the limit. Evict a whole oldest
		// entry, keeping insertion order and all newer paths intact.
		const std::string added = "/new.iso";
		const auto mixed = saveToDatabase({"/bad\r.iso", added, std::string("/bad\0.iso", 9), "/bad\n.iso", added});
		CHECK(mixed.status == DatabaseSaveStatus::Updated && mixed.added == 1);
		paths.erase(paths.begin());
		paths.push_back(added);
		loadFromDatabase(loaded);
		CHECK(loaded == paths);
		CHECK(fs::file_size(GlobalState::databaseFilePath) ==
			GlobalState::maxDatabaseSize - 1024 + added.size() + 1);
		CHECK(saveToDatabase({added}).status == DatabaseSaveStatus::Unchanged);

		// Lowering the limit takes effect on the next write, leaving reads intact.
		CHECK(applyConfigEffects({{"capacity", "1"}}, "capacity"));
		loadFromDatabase(loaded);
		CHECK(loaded == paths);
		CHECK(saveToDatabase({"/last.iso"}).added == 1);
		loadFromDatabase(loaded);
		paths.erase(paths.begin(), paths.end() - 1024);
		paths.push_back("/last.iso");
		CHECK(loaded == paths);
		CHECK(fs::file_size(GlobalState::databaseFilePath) <= 1024 * 1024);
		fs::remove(GlobalState::databaseFilePath);
	}

	/** @brief A failed config read must never authorize eviction during import or cleanup. */
	static void testUnreadableDatabaseLimit() {
		TempDir tmp;
		const auto config = (tmp.path / "config").string();
		const auto& db = GlobalState::databaseFilePath;
		const auto existing = (tmp.path / "kept.iso").string();
		writeFile(existing, "iso");
		writeFile(config, "capacity = 4\n");
		fs::permissions(config, fs::perms::none);
		readUserConfigLists(config);
		CHECK(GlobalState::maxDatabaseSize == 0);
		CHECK(saveToDatabase({existing}).status == DatabaseSaveStatus::Updated);

		std::string seed;
		const auto line = existing + '\n';
		while (seed.size() <= 1024 * 1024) {
			seed += line;
		}
		seed += (tmp.path / "missing.iso").string() + '\n';
		writeFile(db, seed);
		CHECK(saveToDatabase({"/new.iso"}).status == DatabaseSaveStatus::Failed);
		CHECK_EQ(readFile(db), seed);
		removeNonExistentPathsFromDatabase();
		CHECK_EQ(readFile(db), seed);

		fs::permissions(config, fs::perms::owner_all);
		CHECK(flushCache(config).has_value());
		CHECK_EQ(readFile(config), "capacity = 4\n");
		ConfigCache::clear();
		readUserConfigLists(config);
		CHECK(GlobalState::maxDatabaseSize == 4 * 1024 * 1024);
		CHECK(saveToDatabase({"/new.iso"}).added == 1);
		CHECK_EQ(readFile(db), seed + "/new.iso\n");
		fs::remove(db);

		ConfigCache::clear();
		fs::remove(config);
		readUserConfigLists(config);
		CHECK(GlobalState::maxDatabaseSize == 1024 * 1024);
		ConfigCache::clear();
	}

	/**
	 * @brief Check which entries survive cleanup of an oversized database.
	 */
	static void testOversizedDatabaseCleanup() {
		TempDir tmp;
		const std::string oldest = (tmp.path / "oldest.iso").string();
		const std::string newest = (tmp.path / "newest.iso").string();
		writeFile(oldest, "oldest");
		writeFile(newest, "newest");
		const std::string missing = (tmp.path / "missing.iso").string();
		const std::string line = newest + '\n';
		const auto count = GlobalState::maxDatabaseSize / line.size();
		// Simulate an oversized file created by an older release. A repeated
		// valid path keeps the fixture small while exercising the cleanup writer.
		std::string seed = oldest + '\n' + missing + '\n';
		for (std::size_t i = 0; i < count + 1; ++i) {
			seed += line;
		}
		writeFile(GlobalState::databaseFilePath, seed);
		std::vector<std::string> loaded;
		removeNonExistentPathsFromDatabase(&loaded);
		CHECK(loaded == std::vector<std::string>(count, newest));
		CHECK(fs::file_size(GlobalState::databaseFilePath) == count * line.size());
		std::vector<std::string> persisted;
		loadFromDatabase(persisted);
		CHECK(persisted == loaded);
		fs::remove(GlobalState::databaseFilePath);
	}

	/** @brief Verify that a writer lock failure is reported separately from an unchanged import. */
	static void checkRefreshLockFailure(DatabaseRefreshResult& input) {
		const auto lockPath = GlobalState::databaseFilePath + ".lock";
		CHECK(fs::remove(lockPath));
		CHECK(fs::create_directory(lockPath));
		const auto failed = finalizeDatabaseRefresh(input);
		CHECK(failed.saveFailed && !failed.saveSuccess && !failed.newISOFound && !failed.deltaCount);
		CHECK(fs::remove(lockPath));
	}

	/**
	 * @brief Check the summary produced by a database refresh.
	 */
	static void testRefreshReport() {
		TempDir tmp;
		const std::string first = (tmp.path / "first.iso").string();
		const std::string second = (tmp.path / "second.iso").string();
		writeFile(first, "first"); writeFile(second, "second");
		CHECK(saveToDatabase({first}).status == DatabaseSaveStatus::Updated);
		std::vector<std::string> files{first, second, second}, valid{tmp.path.string()};
		std::unordered_set<std::string> invalid{"missing"}, errors{"diagnostic"};
		std::atomic<std::size_t> total{2};
		bool found = true;
		const auto start = std::chrono::duration_cast<std::chrono::nanoseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		DatabaseRefreshResult input{files, valid, invalid, errors, total, found, start};
		const auto report = finalizeDatabaseRefresh(input);
		CHECK(report.saveSuccess && report.newISOFound && report.deltaCount == 1);
		CHECK(report.totalProcessed == 2 && report.totalElapsed >= 0.0 && report.hasValidPaths && report.hasIsoFiles);
		CHECK(report.invalidPaths == invalid && report.uniqueErrorMessages == errors);
		CHECK(!report.cancelled && isoListStore.view() == std::vector<std::string>{first});
		const auto repeated = finalizeDatabaseRefresh(input);
		CHECK(!repeated.saveFailed && !repeated.saveSuccess && !repeated.newISOFound && repeated.deltaCount == 0);
		checkRefreshLockFailure(input);
		files.push_back((tmp.path / "cancelled.iso").string()); found = true;
		GlobalState::g_operationCancelled.store(true);
		const auto cancelled = finalizeDatabaseRefresh(input);
		GlobalState::g_operationCancelled.store(false);
		CHECK(cancelled.cancelled && !cancelled.saveSuccess && cancelled.deltaCount == 0);
		std::vector<std::string> persisted;
		loadFromDatabase(persisted);
		CHECK(persisted == std::vector<std::string>({first, second}));
		isoListStore.mutableView().clear();
		fs::remove(GlobalState::databaseFilePath);
	}

	/**
	 * @brief A failed writer-lock acquisition must leave persistent data unchanged.
	 */
	static void testDatabaseLockFailure() {
		const auto lockPath = GlobalState::databaseFilePath + ".lock";
		CHECK(saveToDatabase({"/original.iso"}).status == DatabaseSaveStatus::Updated);
		CHECK(fs::remove(lockPath)); // No other database users in this sandbox.
		CHECK(fs::create_directory(lockPath));
		CHECK(saveToDatabase({"/new.iso"}).status == DatabaseSaveStatus::Failed);
		CHECK(clearDatabase(DatabaseKind::Iso) == ClearResult::Inaccessible);
		std::vector<std::string> displayed{"/original.iso"};
		removeNonExistentPathsFromDatabase(&displayed);
		CHECK(displayed == std::vector<std::string>{"/original.iso"});
		CHECK_EQ(readFile(GlobalState::databaseFilePath), "/original.iso\n");
		CHECK(fs::remove(lockPath));
		CHECK(saveToDatabase({"/new.iso"}).status == DatabaseSaveStatus::Updated);
		CHECK(clearDatabase(DatabaseKind::Iso) == ClearResult::Cleared);
		CHECK(clearDatabase(DatabaseKind::Iso) == ClearResult::AlreadyEmpty);
		CHECK(fs::file_size(GlobalState::databaseFilePath) == 0);
		CHECK(fs::is_regular_file(lockPath));
		fs::remove(GlobalState::databaseFilePath);
		CHECK(clearDatabase(DatabaseKind::Iso) == ClearResult::AlreadyEmpty);
		CHECK(!fs::exists(GlobalState::databaseFilePath));
	}

	/** @brief Keep unreadable snapshots and temporarily inaccessible paths intact. */
	static void testDatabaseReadFailure() {
		const auto& db = GlobalState::databaseFilePath;
		writeFile(db, "/existing.iso\n");
		fs::permissions(db, fs::perms::none);
		const auto failed = saveToDatabase({"/new.iso"});
		fs::permissions(db, fs::perms::owner_all);
		CHECK(failed.status == DatabaseSaveStatus::Failed);
		CHECK_EQ(readFile(db), "/existing.iso\n");
		TempDir tmp;
		const auto hidden = tmp.path / "private";
		fs::create_directory(hidden);
		const auto kept = (hidden / "hidden.iso").string();
		writeFile(kept, "iso");
		writeFile(db, kept + "\n" + (tmp.path / "gone.iso").string() + "\n");
		fs::permissions(hidden, fs::perms::none);
		std::vector<std::string> displayed;
		removeNonExistentPathsFromDatabase(&displayed);
		fs::permissions(hidden, fs::perms::owner_all);
		CHECK(displayed == std::vector<std::string>{kept});
		CHECK_EQ(readFile(db), kept + "\n");
		fs::remove(db);
	}

	/** @brief Prune old file-link rows while preserving files reached through a directory alias. */
	static void testLinkedRows() {
		TempDir tmp;
		const auto dir = tmp.path/"real", alias = tmp.path/"alias", link = tmp.path/"link.iso";
		fs::create_directory(dir);
		fs::create_directory_symlink(dir, alias);
		writeFile(dir/"disc.iso", "image");
		writeFile(link, "original");
		CHECK(saveToDatabase({link.string()}).added == 1);
		CHECK(fs::remove(link));
		fs::create_symlink(dir/"disc.iso", link);
		fs::create_symlink("cycle.iso", tmp.path/"cycle.iso");
		const auto kept = (alias/"disc.iso").string();
		const auto& db = GlobalState::databaseFilePath;
		CHECK(saveToDatabase({kept, (tmp.path/"cycle.iso").string()}).added == 2);
		std::vector<std::string> displayed;
		removeNonExistentPathsFromDatabase(&displayed);
		CHECK(displayed == std::vector<std::string>{kept});
		CHECK_EQ(readFile(db), kept + "\n");
		CHECK(fs::is_symlink(link) && readFile(link) == "image");
		fs::remove(db);
	}

	/** @brief A filtered reload must see the pre-import snapshot even after pruning. */
	static void testDeferredPrune() {
		TempDir tmp;
		const auto kept = (tmp.path/"match1.iso").string();
		const auto added = (tmp.path/"match2.iso").string();
		const auto stale = (tmp.path/"gone.iso").string();
		writeFile(kept, "first");
		writeFile(added, "second");
		const std::vector<std::string> previous{kept, stale};
		writeFile(GlobalState::databaseFilePath, kept + "\n" + stale + "\n");
		isoListStore.mutableView() = previous;
		CHECK(saveToDatabase({added}).added == 1);
		CHECK(isoListStore.consumeDirty());
		removeNonExistentPathsFromDatabase();
		CHECK(isoListStore.consumeDirty());
		CHECK(isoListStore.view() == previous);
		CHECK_EQ(readFile(GlobalState::databaseFilePath), kept + "\n" + added + "\n");
		isoListStore.mutableView().clear();
		CHECK(fs::remove(GlobalState::databaseFilePath));
	}

	/** @brief A cancelled import must leave the saved snapshot intact. */
	static void testCancelledImport() {
		const auto before = readFile(GlobalState::databaseFilePath);
		const std::atomic<bool> cancelled{true};
		const auto result = saveToDatabase({"/cancelled.iso"}, &cancelled);
		CHECK(result.status != DatabaseSaveStatus::Updated);
		CHECK(result.added == 0);
		CHECK_EQ(readFile(GlobalState::databaseFilePath), before);
	}

	/**
	 * @brief Exercise database persistence and concurrent updates.
	 */
	void database() {
		// The runner sets HOME before process startup. Refuse to touch any other DB.
		const char* home = std::getenv("HOME");
		const char* sandbox = std::getenv("ISOCMD_TEST_SANDBOX");
		CHECK(home && sandbox && fs::path(home) == fs::path(sandbox) / "home");
		CHECK(fs::path(GlobalState::databaseFilePath).parent_path() == fs::path(home) / ".local/share/isocmd/database");
		CHECK(!fs::exists(GlobalState::databaseFilePath));
		std::vector<std::string> previous{"/previous.iso"};
		loadFromDatabase(previous);
		CHECK(previous == std::vector<std::string>{"/previous.iso"});
		fs::create_directories(GlobalState::databaseDirectory);
		writeFile(GlobalState::databaseFilePath, "");
		loadFromDatabase(previous);
		CHECK(previous.empty());
		fs::remove(GlobalState::databaseFilePath);
		TempDir tmp;
		const auto a = (tmp.path / "a.iso").string(), b = (tmp.path / "β.iso").string();
		writeFile(a, "a"); writeFile(b, "b");
		const auto saved = saveToDatabase({a, a, b});
		CHECK(saved.status == DatabaseSaveStatus::Updated && saved.added == 2);
		const auto unchanged = saveToDatabase({a, b});
		CHECK(unchanged.status == DatabaseSaveStatus::Unchanged && unchanged.added == 0);
		CHECK(saveToDatabase({b, a}).status == DatabaseSaveStatus::Unchanged);
		std::vector<std::string> loaded;
		loadFromDatabase(loaded); CHECK(loaded == std::vector<std::string>({a, b}));
		testCancelledImport();
		// Concurrent writers with overlapping paths: each unique path persists once.
		std::vector<std::string> expected{a, b};
		for (int i = 0; i<32; ++i) {
			expected.push_back((tmp.path / (std::to_string(i)+".iso")).string());
			writeFile(expected.back(), "x");
		}
		std::vector<std::jthread> workers;
		for (int w = 0; w<4; ++w) {
			workers.emplace_back([&, w] {
				for (int j = 0; j<8; ++j) {
					saveToDatabase({a, expected[2+w*8+j]});
				}
			});
		}
		workers.clear();
		loadFromDatabase(loaded);
		std::sort(loaded.begin(), loaded.end()); std::sort(expected.begin(), expected.end());
		CHECK(loaded == expected);
		fs::remove(a); fs::remove(b);
		removeNonExistentPathsFromDatabase(&loaded);
		std::erase(expected, a); std::erase(expected, b);
		std::sort(loaded.begin(), loaded.end()); CHECK(loaded == expected);
		std::vector<std::string> persisted;
		loadFromDatabase(persisted); std::sort(persisted.begin(), persisted.end()); CHECK(persisted == expected);
		// Parsing preserves order, CRLF stripping, blank-line skipping, and an
		// unterminated last entry; cache rewrite also handles long paths.
		const std::string longPath = "/" + std::string(4096, 'x') + ".iso";
		writeFile(GlobalState::databaseFilePath, "\n\r\n" + a + "\r\n" + longPath + "\n" + b);
		loadFromDatabase(loaded);
		CHECK(loaded == std::vector<std::string>({a, longPath, b}));
		CHECK(saveToDatabase({"/another.iso"}).status == DatabaseSaveStatus::Updated);
		loadFromDatabase(loaded);
		CHECK(loaded == std::vector<std::string>({a, longPath, b, "/another.iso"}));
		fs::remove(GlobalState::databaseFilePath);
		testDeferredPrune();
		testLinkedRows();
		testDatabaseByteLimit();
		testOversizedDatabaseCleanup();
		testUnreadableDatabaseLimit();
		testRefreshReport();
		testDatabaseLockFailure();
		testDatabaseReadFailure();
	}
} // namespace isocmd_tests
