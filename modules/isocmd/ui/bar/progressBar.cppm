// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.ui.bar.progressBar;

import std;

export extern "C++" {

/// Progress inputs; borrowed counters and flags must outlive the renderer.
struct ProgressBarContext {
    std::atomic<std::size_t>* completedBytes;
    std::size_t totalBytes;
    std::atomic<std::size_t>* completedTasks;
    std::atomic<std::size_t>* failedTasks;
    std::size_t totalTasks;
    std::atomic<bool>* isComplete;
    bool* verbose;
    std::string operation;
    std::string header = "";
    std::atomic<std::size_t>* skippedTasks = nullptr;
    std::atomic<std::size_t>* cancelledTasks = nullptr;
    bool syntheticTaskBytes = false;
};

/**
- Renders a visual progress bar based on byte count and task completion.
- An optional skipped-task counter advances progress without adding successes.
- An optional cancelled-task counter excludes cancelled failures from final task progress.
 */
void displayProgressBarWithSize(const ProgressBarContext& context);

/**
 * @brief Starts the progress renderer on a dedicated thread.
 *
 * Copies the operation and header strings into the thread's argument storage,
 * just like constructing std::thread directly. Counter and verbose pointers
 * retain their existing lifetimes; the caller must join the returned thread.
 */
std::thread launchProgressBar(ProgressBarContext context);

} // extern "C++"
