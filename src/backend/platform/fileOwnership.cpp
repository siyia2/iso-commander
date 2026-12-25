// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file fileOwnership.cpp
 * @brief Lookup of the invoking user and group for ownership changes.
 */

module isocmd.backend.platform.fileOwnership;

import std;
import isocmd.backend.platform.posix;

namespace {
	/**
	 * @brief Parse a decimal sudo ID with the original strtoul semantics.
	 */
	std::optional<unsigned long> parseOwnerId(const char* text) {
		char* end;
		posix::error() = 0;
		const auto id = std::strtoul(text, &end, 10);
		if (posix::error() || end == text || *end) {
			return std::nullopt;
		}
		return id;
	}
} // namespace

/**
 * @brief Use both effective IDs if either variable is absent or the UID is invalid.
 * A malformed GID alone only changes the group fallback.
 */
std::pair<posix::uid_t, posix::gid_t> invokingOwner() {
	const char* user = std::getenv("SUDO_UID");
	const char* group = std::getenv("SUDO_GID");
	if (user && group) {
		if (auto uid = parseOwnerId(user)) {
			const auto gid = parseOwnerId(group);
			return {static_cast<posix::uid_t>(*uid),
			        gid ? static_cast<posix::gid_t>(*gid) : posix::getegid()};
		}
	}
	return {posix::geteuid(), posix::getegid()};
}
