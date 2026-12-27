// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mount.cpp
 * @brief Checks real ISO mounting and unmounting in an isolated mount namespace.
 */

#include "../common/testHarness.h"

import isocmd.backend.infra.cancellation;
import isocmd.backend.ops.mounts.mount;
import isocmd.backend.ops.mounts.umount;

namespace isocmd_tests {
	void unmountFaults();
	/**
	 * @brief Validates the private mount namespace and returns the sandbox path.
	 */
	static fs::path validateMountSandbox() {
		const char* env = std::getenv("ISOCMD_TEST_SANDBOX"); CHECK(env);
		const auto sandbox = fs::canonical(env), mountRoot = sandbox/"mnt";
		CHECK(posix::geteuid() == 0 && fs::current_path() == sandbox);
		// The shell has bind-mounted a private, empty directory over /mnt
		// inside a fresh mount namespace. Fail closed if that setup is absent.
		posix::Stat real{}, isolated{}, ns{}, host{};
		CHECK(posix::stat("/mnt", &real) == 0 && posix::stat(mountRoot.c_str(), &isolated) == 0);
		CHECK(real.st_dev == isolated.st_dev && real.st_ino == isolated.st_ino && fs::is_empty("/mnt"));
		CHECK(posix::stat("/proc/self/ns/mnt", &ns) == 0 && posix::stat("/proc/1/ns/mnt", &host) == 0 && ns.st_ino != host.st_ino);
		return sandbox;
	}

	/**
	 * @brief Checks cancelled mount/unmount accounting and subsequent recovery.
	 */
	static void checkMountCancellation(
		const fs::path& iso, const fs::path& mountPoint,
		std::atomic<std::size_t>& done, std::atomic<std::size_t>& failed,
		std::atomic<std::size_t>& skipped) {
		std::atomic<std::size_t> cancelled{0};
		GlobalState::g_operationCancelled = true;
		mountIsoFiles({iso.string()}, &done, &failed, &skipped, true, &cancelled);
		CHECK(done == 1 && failed == 1 && skipped == 1 && cancelled == 1);
		unmountISO({mountPoint.string()}, &done, &failed, true, &cancelled);
		CHECK(done == 1 && failed == 2 && cancelled == 2 && fs::exists(mountPoint));
		GlobalState::g_operationCancelled = false;
		unmountISO({mountPoint.string()}, &done, &failed, true, &cancelled);
		CHECK(done == 2 && failed == 2 && skipped == 1 && cancelled == 2 && !fs::exists(mountPoint));
	}

	/**
	 * @brief Checks mounting, duplicate-mount skipping, reading and unmounting.
	 */
	static void checkMountLifecycle(const fs::path& sandbox) {
		const auto iso = sandbox/"mount.iso";
		CHECK(fs::is_regular_file(iso) && !fs::is_symlink(iso));
		std::atomic<std::size_t> done{0}, failed{0}, skipped{0};
		mountIsoFiles({iso.string()}, &done, &failed, &skipped, true);
		CHECK(done == 1 && failed == 0 && skipped == 0);
		mountIsoFiles({iso.string()}, &done, &failed, &skipped, true);
		CHECK(done == 1 && failed == 0 && skipped == 1);
		std::vector<fs::path> mounts;
		for (const auto& entry:fs::directory_iterator("/mnt/ISOs")) {
			mounts.push_back(entry.path());
		}
		CHECK(mounts.size() == 1 && fs::is_directory(mounts[0]));
		// Rock Ridge preserves the lowercase filename from the generated fixture.
		CHECK(readFile(mounts[0]/"marker.txt") == "isocmd mount test\n");
		checkMountCancellation(iso, mounts[0], done, failed, skipped);
	}

	/**
	 * @brief Checks a real mount and unmount using the private namespace fixture.
	 */
	int mountTest() {
		try {
			const auto sandbox = validateMountSandbox();
			unmountFaults();
			checkMountLifecycle(sandbox);
			std::cout << "PASS: ISO mount, read and unmount in private namespace\n";
			return 0;
		} catch (const std::exception& e) { std::cerr << isocmd_tests::failureReport("mount integration", e.what()); return 1; }
	}
} // namespace isocmd_tests
