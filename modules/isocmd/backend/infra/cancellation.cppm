// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cancellation.cppm
 * @brief Shared cancellation state and operation checkpoints.
 */

export module isocmd.backend.infra.cancellation;

import std;

export {
	namespace GlobalState {
		/**
		 * @brief Set (e.g. by the SIGINT handler) to ask long-running operations to stop.
		 */
		inline std::atomic<bool> g_operationCancelled{false};

		/**
		 * @brief Records a cancellation only when the current operation actually observes it.
		 */
		inline bool observeCancellation(std::atomic<bool>* observed) noexcept {
			if (!g_operationCancelled.load()) {
				return false;
			}
			if (observed) {
				observed->store(true, std::memory_order_relaxed);
			}
			return true;
		}
	} // namespace GlobalState
}
