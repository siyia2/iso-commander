// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mode.cppm
 * @brief Shared flag for noninteractive command execution.
 */

export module isocmd.backend.app.mode;

import std;

export {
	namespace GlobalState {
		inline std::atomic<bool> isNonInteractive{false};
	} // namespace GlobalState
}
