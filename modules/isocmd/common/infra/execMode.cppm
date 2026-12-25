// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file execMode.cppm
 * @brief Shared flag for noninteractive command execution.
 */

export module isocmd.common.infra.execMode;

import std;

export {
	namespace GlobalState {
		inline std::atomic<bool> isNonInteractive{false};
	} // namespace GlobalState
}
