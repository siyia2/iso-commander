// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file bgImport.cpp
 * @brief Exercises background import, deduplication, cancellation and restart.
 */

#include "../common/testHarness.h"

import isocmd.backend.config.paths;
import isocmd.backend.infra.refreshState;
import isocmd.backend.database.bgImport;
import isocmd.backend.database.storage;

namespace isocmd_tests {
	/**
	 * @brief Exercise background import, deduplication and restart.
	 */
	void backgroundImport() {
		const char* home = std::getenv("HOME"), *sandbox = std::getenv("ISOCMD_TEST_SANDBOX");
		CHECK(home && sandbox && fs::path(home) == fs::path(sandbox)/"home");
		CHECK(fs::path(GlobalState::databaseFilePath).parent_path() == fs::path(home)/".local/share/isocmd/database");
		CHECK(fs::path(GlobalState::historyFilePath).parent_path() == fs::path(GlobalState::databaseFilePath).parent_path());
		CHECK(!fs::exists(GlobalState::databaseFilePath));
		fs::create_directories(GlobalState::databaseDirectory);
		TempDir tmp; fs::create_directories(tmp.path/"nested");
		const auto a = tmp.path/"a.iso", b = tmp.path/"nested/b.ISO", c = tmp.path/"nested/c.iso";
		writeFile(a, "a"); writeFile(b, "b"); writeFile(tmp.path/"ignore.txt", "x");
		fs::create_directory_symlink(tmp.path/"nested", tmp.path/"alias");
		writeFile(GlobalState::historyFilePath, ";;"+tmp.path.string()+";relative;"+tmp.path.string()+"/;\n"+tmp.path.string()+"\n");
		auto run = [](bool stop) {
			auto state = std::make_shared<RefreshState>(); state->workers.isImportRunning = true; state->workers.stopImport = stop;
			// Hold the predicate mutex before starting the producer so even an
			// immediate cancellation must synchronize with the wait transition.
			std::jthread worker;
			bool completed;
			{
				std::unique_lock lock(state->workers.importMutex);
				worker = std::jthread([state]{ backgroundDatabaseImport(state); });
				completed = state->workers.importCV.wait_for(lock, std::chrono::seconds(10), [&] {
					return !state->workers.isImportRunning.load();
				});
			}
			worker.join();
			CHECK(completed);
			CHECK(state->workers.activeWorkers == 0);
		};
		run(false);
		auto verify = [&](std::vector<std::string> expected) { std::vector<std::string> got; loadFromDatabase(got); std::sort(got.begin(), got.end()); std::sort(expected.begin(), expected.end()); CHECK(got == expected); };
		verify({a.string(), b.string()}); run(false); verify({a.string(), b.string()});

		// Simulate history saved with the original spelling by interactive search.
		const auto root = tmp.path.string();
		const auto repeatedSlash = tmp.path.parent_path().string() + "//" + tmp.path.filename().string();
		writeFile(GlobalState::historyFilePath, root + "/./;" + root + "/nested/..;" + repeatedSlash + "/;" + root + "\n");
		run(false); verify({a.string(), b.string()});
		CHECK(normalizeIsoSearchPath(root) == root);
		CHECK(normalizeIsoSearchPath(root + "/") == root);
		CHECK(normalizeIsoSearchPath("/") == "/");
		CHECK(normalizeIsoSearchPath(root + "/./") == root);
		CHECK(normalizeIsoSearchPath(root + "/nested/..") == root);
		CHECK(normalizeIsoSearchPath(repeatedSlash) == root);
		CHECK(normalizeIsoSearchPath("///") == "/");
		CHECK(!normalizeIsoSearchPath(root + "/missing/.."));

		// Repeated multi-root histories must not widen a single deep root to its parent.
		std::string repeated;
		for (int i = 0; i < 128; ++i) {
			repeated += root + "/nested;" + root + "/nested/;" + root + "/nested/.\n";
		}
		fs::remove(GlobalState::databaseFilePath);
		writeFile(GlobalState::historyFilePath, repeated);
		run(false); verify({b.string()});
		writeFile(GlobalState::historyFilePath, root + "\n");
		run(false); verify({a.string(), b.string()});

		writeFile(c, "c"); run(true); verify({a.string(), b.string()});
		run(false); verify({a.string(), b.string(), c.string()});
		fs::remove(GlobalState::historyFilePath); run(false); verify({a.string(), b.string(), c.string()});
		fs::remove(GlobalState::databaseFilePath);

		// Explicit symlink roots are still scanned using their entered spelling.
		writeFile(GlobalState::historyFilePath, root + "/alias/./\n");
		run(false);
		verify({(tmp.path/"alias/b.ISO").string(), (tmp.path/"alias/c.iso").string()});
		fs::remove(GlobalState::databaseFilePath);

		// Do not collapse a symlink/.. path to the wrong parent directory.
		fs::create_directories(tmp.path/"target;with space/deep");
		const auto target = tmp.path/"target;with space/only.iso";
		writeFile(target, "target");
		fs::create_directory_symlink(tmp.path/"target;with space/deep", tmp.path/"jump");
		CHECK(normalizeIsoSearchPath(root + "/jump/..") == fs::canonical(tmp.path/"target;with space").string());
		writeFile(GlobalState::historyFilePath, root + "/jump/..\n");
		run(false); verify({target.string()});
		// A symlink loop fails directory lookup even when tests run as root.
		fs::create_symlink("loop", tmp.path / "loop");
		CHECK(!isValidDirectory(root + "/loop"));
		writeFile(GlobalState::historyFilePath, root + "/loop\n");
		run(false); verify({target.string()});
		writeFile(GlobalState::historyFilePath, root + "/nested\n");
		run(false); verify({target.string(), b.string(), c.string()});
		fs::remove(GlobalState::databaseFilePath);

		// Exercise a two-component ancestor and its private three-component subtree only
		// when the sandbox itself has the required depth. Never widen beyond the sandbox.
		if (std::ranges::count(std::string_view(sandbox), '/') == 2) {
			const auto library = fs::path(sandbox)/"library";
			fs::create_directories(library/"linux/arch");
			fs::create_directories(library/"linux/debian");
			fs::create_directories(library/"bsd/freebsd");
			fs::create_directories(library/"games");
			const auto direct = fs::path(sandbox)/"direct.iso";
			const auto arch = library/"linux/arch/os.iso", games = library/"games/game.iso";
			writeFile(direct, "direct"); writeFile(arch, "arch"); writeFile(games, "game");
			const auto linuxRoot = (library/"linux").string();
			writeFile(GlobalState::historyFilePath, std::string(sandbox) + ";" + linuxRoot + "/arch\n");
			run(false);
			verify({direct.string(), arch.string()});
			fs::remove(GlobalState::databaseFilePath);

			// Both siblings and cousins restore discovery throughout the common prefix.
			for (const auto& other : {library/"linux/debian", library/"bsd/freebsd"}) {
				writeFile(GlobalState::historyFilePath, linuxRoot + "/arch;" + other.string() + "\n");
				run(false);
				verify({arch.string(), games.string()});
				fs::remove(GlobalState::databaseFilePath);
			}

			// Explicit aliases survive grouping even though recursive scans skip links.
			fs::create_directory_symlink(tmp.path/"nested", library/"alias");
			writeFile(GlobalState::historyFilePath, library.string() + ";" + (library/"alias").string() + "\n");
			run(false);
			verify({arch.string(), games.string(), (library/"alias/b.ISO").string(), (library/"alias/c.iso").string()});
			fs::remove(GlobalState::databaseFilePath);
			fs::remove(direct);
			fs::remove_all(library);
		}
		fs::remove(GlobalState::historyFilePath);
	}
} // namespace isocmd_tests
