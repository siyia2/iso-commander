// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file instanceLockState.cppm
 * @brief Process-wide descriptor for the single-instance lock.
 */

export module isocmd.common.infra.instanceLockState;

export {
	namespace GlobalState {
		inline int lockFileDescriptor = -1;
	} // namespace GlobalState
}
