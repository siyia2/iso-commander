// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mountBatch.cpp
 * @brief Processes interactive user input into mount and unmount batches,
 *        coordinating execution, progress and result collection.
 */

/**
 * Resolves selected rows for mounting or unmounting and dispatches the operation.
 */

module isocmd.frontend.tui.proc.mountBatch;

import std;
import isocmd.backend.ops.shared.results;
import isocmd.backend.threadpool.workerGroup;

import isocmd.backend.infra.cancellation;
import isocmd.backend.threadpool.threadCaps;
import isocmd.frontend.common.terminal.control;
import isocmd.frontend.tui.input.parsing.tokenize;
import isocmd.backend.ops.mounts.mount;
import isocmd.backend.ops.mounts.umount;
import isocmd.frontend.common.output.bar.progress;
import isocmd.backend.threadpool.threadpool;

namespace fs = std::filesystem;

/**
 * @brief Resolves raw user input into a list of 1-based file indices to process.
 *
 * Expands `"00"` to all indices in @p files, or tokenizes @p input via
 * `tokenizeInput`. Returns an empty vector when no valid indices are selected.
 *
 * @param input Raw user input string (comma/space separated indices or `"00"`).
 * @param files Master list of available ISO file paths.
 * @return Vector of selected 1-based file indices.
 */
static std::vector<int> resolveSelectedIndices(const std::string& input,
	const std::vector<std::string>& files) {
	std::unordered_set<int> indicesToProcess;

	if (input == "00") {
		for (int i = 1; i <= static_cast<int>(files.size()); ++i) {
			indicesToProcess.insert(i);
		}
	} else {
		tokenizeInput(input, files, indicesToProcess);
	}

	return {indicesToProcess.begin(), indicesToProcess.end()};
}

/**
 * @brief Visit the selection in round-robin order without copying indices into per-job vectors.
 *
 * Keep the two-job floor and the 100-item limit per chunk. Only the pool
 * bounds the number of jobs that can run at once when the limit adds jobs.
 */
static void runWorkerChunks(ThreadPool& pool, const std::vector<int>& indices,
	const std::vector<std::string>& files, OperationBatchResults& r, bool isUnmount) {
	const auto cap = isUnmount ? GlobalThreadCaps::UMOUNT_THREAD_CAP : GlobalThreadCaps::MOUNT_THREAD_CAP;
	const auto workers = std::min({indices.size(), cap, pool.threadCount()});
	const auto chunks = std::max({std::size_t{2}, workers, (indices.size() + 99) / 100});
	WorkerGroup<void> jobs(pool, chunks);
	for (std::size_t start = 0; start < chunks; ++start) {
		jobs.submit([&files, &r, &indices, start, chunks, isUnmount] {
			std::vector<std::string> paths;
			paths.reserve((indices.size() + chunks - 1 - start) / chunks);
			for (auto i = start; i < indices.size(); i += chunks) {
				paths.push_back(files[indices[i] - 1]);
			}
			if (isUnmount) {
				unmountISO(paths, &r.completedTasks, &r.failedTasks, false, &r.cancelledTasks);
			} else {
				mountIsoFiles(paths, &r.completedTasks, &r.failedTasks, &r.skippedTasks, false,
					&r.cancelledTasks);
			}
		});
	}
	jobs.wait();
}

/**
 * @brief Orchestrates the mounting or unmounting of ISO files using a static
 *        thread pool and progress tracking.
 *
 * Schedules round-robin chunks of at most 100 indices, one job per chunk
 * on the shared static pool, and drives a live progress bar on a dedicated
 * thread. Blocks until every worker finishes and the progress thread has been
 * joined. On unmount, sets @p resetFilterAfterOperation to false if no task completed,
 * so the caller's loop can react. Removes /mnt/ISOs after processing if it
 * has become empty.
 *
 * @param input           Raw user input string (comma/space separated indices
 *                        or "00" for all).
 * @param files           The master list of available ISO file paths.
 * @param resetFilterAfterOperation [out] Set to `false` when the selection is empty or
 *                        when an unmount operation completes zero tasks, so the
 *                        caller's execution loop can react.
 * @param verbose         Toggle for detailed per-file progress output; forwarded
 *                        to the progress-display thread, which may update it
 *                        based on a user prompt.
 * @param isUnmount       Set to true for unmounting, false for mounting.
 */
void processInputForMountOrUmount(const std::string& input,
	const std::vector<std::string>& files,
	bool& resetFilterAfterOperation,
	bool& verbose,
	bool isUnmount) {
	setupSignalHandlerCancellations();
	GlobalState::g_operationCancelled.store(false);

	const std::vector<int> selectedIndices = resolveSelectedIndices(input, files);
	if (selectedIndices.empty()) {
		if (isUnmount) {
			resetFilterAfterOperation = false;
		}
		return;
	}

	auto& pool = getStaticThreadPool();
	BatchProgress progress(ProgressMode::MountList, isUnmount ? "umount" : "mount", selectedIndices.size(), 0,
		verbose);
	runWorkerChunks(pool, selectedIndices, files, progress.results, isUnmount);
	if (progress.results.completedTasks == 0 && isUnmount) {
		resetFilterAfterOperation = false;
	}
	progress.finish();

	std::error_code ec;
	fs::remove("/mnt/ISOs", ec);
}
