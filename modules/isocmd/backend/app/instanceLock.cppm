// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file instanceLock.cppm
 * @brief Process-wide descriptor for the single-instance lock.
 */

export module isocmd.backend.app.instanceLock;

export {
	namespace GlobalState {
		inline int lockFileDescriptor = -1;
	} // namespace GlobalState
}
