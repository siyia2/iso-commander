// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file
 * @brief Checks database persistence, deduplication and concurrent updates.
 */

#include "../common/testHarness.h"

import isocmd.core.paths;
import isocmd.database.databaseOps;

namespace isocmd_tests {

	static void testDatabaseByteLimit() {

		// Each synthetic path occupies exactly 1024 serialized bytes, including
		// the newline. The UTF-8 character must count as bytes, not code points.
		std::vector<std::string> paths;
		for (std::size_t i = 0; i < GlobalState::maxDatabaseSize / 1024; ++i) {
			std::string path = "/" + std::to_string(i) + "/β";
			path.append(1023 - path.size() - 4, 'x');
			paths.push_back(path + ".iso");
		}
		CHECK(saveToDatabase(paths, nullptr));
		CHECK(fs::file_size(GlobalState::databaseFilePath) == GlobalState::maxDatabaseSize);
		std::vector<std::string> loaded;
		loadFromDatabase(loaded);
		CHECK(loaded == paths);

		// Any additional entry would exceed the limit. Evict a whole oldest
		// entry, keeping insertion order and all newer paths intact.
		const std::string added = "/new.iso";
		CHECK(saveToDatabase({added}, nullptr));
		paths.erase(paths.begin());
		paths.push_back(added);
		loadFromDatabase(loaded);
		CHECK(loaded == paths);
		CHECK(fs::file_size(GlobalState::databaseFilePath) ==
		      GlobalState::maxDatabaseSize - 1024 + added.size() + 1);
		CHECK(!saveToDatabase({added}, nullptr));
		fs::remove(GlobalState::databaseFilePath);

	}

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
		for (std::size_t i = 0; i < count + 1; ++i) seed += line;
		writeFile(GlobalState::databaseFilePath, seed);
		std::vector<std::string> loaded;
		removeNonExistentPathsFromDatabase(loaded);
		CHECK(loaded == std::vector<std::string>(count, newest));
		CHECK(fs::file_size(GlobalState::databaseFilePath) == count * line.size());
		std::vector<std::string> persisted;
		loadFromDatabase(persisted);
		CHECK(persisted == loaded);
		fs::remove(GlobalState::databaseFilePath);

	}

	void database() {

		// The runner sets HOME before process startup. Refuse to touch any other DB.
		const char* home = std::getenv("HOME");
		const char* sandbox = std::getenv("ISOCMD_TEST_SANDBOX");
		CHECK(home && sandbox && fs::path(home) == fs::path(sandbox) / "home");
		CHECK(fs::path(GlobalState::databaseFilePath).parent_path() == fs::path(home) / ".local/share/isocmd/database");
		CHECK(!fs::exists(GlobalState::databaseFilePath));
		TempDir tmp;
		const auto a = (tmp.path / "a.iso").string(), b = (tmp.path / "β.iso").string();
		writeFile(a, "a"); writeFile(b, "b");
		bool found = false;
		CHECK(saveToDatabase({a, a, b}, &found) && found);
		CHECK(!saveToDatabase({b, a}, &found) && !found);
		std::vector<std::string> loaded;
		loadFromDatabase(loaded); CHECK(loaded == std::vector<std::string>({a, b}));
		// Concurrent writers with overlapping paths: each unique path persists once.
		std::vector<std::string> expected{a, b};
		for (int i = 0; i<32; ++i) {
			expected.push_back((tmp.path / (std::to_string(i)+".iso")).string());
			writeFile(expected.back(), "x");
		}
		std::vector<std::jthread> workers;
		for (int w = 0; w<4; ++w) workers.emplace_back([&, w] {

			for (int j = 0; j<8; ++j) saveToDatabase({a, expected[2+w*8+j]}, nullptr);

		});
		workers.clear();
		loadFromDatabase(loaded);
		std::sort(loaded.begin(), loaded.end()); std::sort(expected.begin(), expected.end());
		CHECK(loaded == expected);
		fs::remove(a); fs::remove(b);
		removeNonExistentPathsFromDatabase(loaded);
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
		CHECK(saveToDatabase({"/another.iso"}, nullptr));
		loadFromDatabase(loaded);
		CHECK(loaded == std::vector<std::string>({a, longPath, b, "/another.iso"}));
		fs::remove(GlobalState::databaseFilePath);
		testDatabaseByteLimit();
		testOversizedDatabaseCleanup();

	}

}
