// SPDX-License-Identifier: GPL-3.0-or-later

/** @file fileOwnership.cpp
 * @brief Verify invoking ownership resolution in isolated process environments.
 */
#include "../common/testHarness.h"

import isocmd.backend.platform.fileOwnership;

namespace isocmd_tests {
	int ownershipEnvironmentTest(const char* uid, const char* gid) {
		try {
			const auto expectedUid = std::string_view(uid) == "effective"
				? posix::geteuid() : static_cast<posix::uid_t>(std::stoul(uid));
			const auto expectedGid = std::string_view(gid) == "effective"
				? posix::getegid() : static_cast<posix::gid_t>(std::stoul(gid));
			CHECK(invokingOwner() == std::make_pair(expectedUid, expectedGid));
			return 0;
		} catch (const std::exception& e) {
			std::cerr << isocmd_tests::failureReport("invoking ownership", e.what());
			return 1;
		}
	}
} // namespace isocmd_tests
