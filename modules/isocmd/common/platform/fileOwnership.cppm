// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file fileOwnership.cppm
 * @brief Numeric ownership for newly created files and directories.
 */

export module isocmd.common.platform.fileOwnership;

import std;
import isocmd.common.platform.posix;

export {
	/**
	 * @brief Resolves the invoking user's numeric ownership IDs.
	 */
	std::pair<posix::uid_t, posix::gid_t> invokingOwner();
}
