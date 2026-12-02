// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.ops.shared.operationResults;

import std;

export extern "C++" {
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
    OperationResultCounts snapshot() const noexcept {
        return {completedTasks.load(), failedTasks.load(), skippedTasks.load(), cancelledTasks.load()};
    }
};
}
