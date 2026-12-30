// SPDX-License-Identifier: GPL-3.0-or-later

/** @file unmountFaults.cpp
 * @brief Reject failed lazy detaches on real empty mounts in the private namespace.
 */

#include <libmount/libmount.h>
#include "../common/testHarness.h"

import isocmd.backend.ops.mounts.umount;
import isocmd.backend.ops.mounts.paths;
import isocmd.backend.ops.shared.results;

namespace {
	constexpr auto busyPath = "/mnt/test-busy";
	constexpr auto interruptedPath = "/mnt/test-interrupted";
	constexpr auto successPath = "/mnt/test-success";
	int injected = 0;
	bool testing = false;
} // namespace

int windowsTestUnmount(libmnt_context*);

/** @brief Fail only the requested lazy detaches, leaving their real mounts active. */
extern "C" int __wrap_mnt_context_umount(libmnt_context* ctx) {
	if (testing && mnt_context_is_lazy(ctx)) {
		const std::string_view target = mnt_context_get_target(ctx);
		if (target == busyPath || target == interruptedPath) {
			++injected;
			posix::error() = target == busyPath ? posix::kEBUSY : posix::kEINTR;
			return -posix::error();
		}
	}
	return windowsTestUnmount(ctx);
}

namespace isocmd_tests {
	/** @brief Exercise a partial batch and retry after clearing the two errors. */
	void unmountFaults() {
		for (auto path : {busyPath, successPath, interruptedPath}) {
			CHECK(fs::create_directory(path));
			CHECK(posix::mount("tmpfs", path, "tmpfs", 0, "size=1m") == 0);
		}
		std::atomic<std::size_t> done{0}, failed{0}, cancelled{0};
		verboseResults.clear();
		testing = true;
		unmountISO({busyPath, successPath, interruptedPath}, &done, &failed, false, &cancelled);
		testing = false;
		CHECK(injected == 2 && done == 1 && failed == 2 && cancelled == 0);
		const auto& records = verboseResults.view().umountRecords;
		CHECK(records.size() == 3 && !records[0].completed && records[1].completed && !records[2].completed);
		CHECK(fs::is_empty(busyPath) && fs::is_empty(interruptedPath) && !fs::exists(successPath));
		unmountISO({busyPath, interruptedPath}, &done, &failed, true, &cancelled);
		CHECK(done == 3 && failed == 2);
		CHECK(!fs::exists(busyPath) && !fs::exists(interruptedPath));
		verboseResults.clear();
	}
} // namespace isocmd_tests
