// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file operationResults.cppm
 * @brief Batch counters and per-item operation results.
 */

export module isocmd.operations.shared.operationResults;

import std;

export {
	// Shared counters retain the existing progress-bar and backend pointer contracts.
	struct OperationResultCounts {
		std::size_t successful, failed, skipped, cancelled;
	};
	struct OperationBatchResults {
		std::atomic<std::size_t> completedBytes{0};
		std::atomic<std::size_t> completedTasks{0};
		std::atomic<std::size_t> failedTasks{0};
		std::atomic<std::size_t> skippedTasks{0};
		std::atomic<std::size_t> cancelledTasks{0};
		// Read after workers finish for a coherent final summary.
		/**
		 * @brief Read the batch counters into a value object for reporting.
		 */
		OperationResultCounts snapshot() const noexcept {
			return {completedTasks.load(), failedTasks.load(), skippedTasks.load(), cancelledTasks.load()};
		}
	};
}
