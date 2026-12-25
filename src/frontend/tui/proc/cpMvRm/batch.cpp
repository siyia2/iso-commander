// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file batch.cpp
 * @brief Processes interactive user input into copy, move and delete batches,
 *        coordinating execution, progress and result collection.
 */

/**
 * Turns a selection of ISO rows into file-operation tasks and coordinates progress reporting.
 */

module isocmd.frontend.tui.proc.cpMvRm.batch;

import std;
import isocmd.backend.ops.shared.results;
import isocmd.backend.threadpool.workerGroup;
import isocmd.frontend.tui.proc.cpMvRm.prompt;
import isocmd.backend.platform.posix;
import isocmd.backend.infra.cancellation;
import isocmd.backend.threadpool.threadCaps;
import isocmd.backend.database.core;
import isocmd.frontend.common.terminal.control;
import isocmd.frontend.tui.input.parsing.tokenize;
import isocmd.backend.ops.cpMvRm.engine;
import isocmd.frontend.common.output.bar.progress;
import isocmd.backend.threadpool.threadpool;
import isocmd.frontend.common.output.verbose;

/**
 * @brief High-level processing functions for copy, move and remove operations.
 */

namespace {
	/**
	 * @brief Groups file indices into chunks for parallel processing, preventing
	 *        race conditions by grouping identical filenames.
	 *
	 * When @p isDelete is false, indices whose files share a base filename are
	 * kept in the same chunk so concurrent workers cannot race on the same
	 * destination name (e.g. two copies into the same directory that would
	 * collide). Remaining unique-name indices are then spread evenly across the
	 * leftover threads. When @p isDelete is true, no such collision is possible,
	 * so indices are spread across at most @p numThreads nonempty chunks.
	 *
	 * @param processedIndices Set of indices selected by the user.
	 * @param isoFiles         Master list of file paths.
	 * @param numThreads       Desired concurrency level.
	 * @param isDelete         True for deletion (skips name-collision grouping).
	 * @return A vector of chunks, where each chunk is a vector of indices.
	 */
	std::vector<std::vector<int>> groupFilesIntoChunksForCpMvRm(
		const std::unordered_set<int>& processedIndices, const std::vector<std::string>& isoFiles,
		unsigned int numThreads, bool isDelete) {
		std::vector<std::vector<int>> chunks;
		std::vector<int> independent;
		if (isDelete) {
			independent.assign(processedIndices.begin(), processedIndices.end());
		} else {
			std::unordered_map<std::string, std::vector<int>> groups;
			for (int idx : processedIndices) {
				groups[std::filesystem::path(isoFiles[idx - 1]).filename().string()].push_back(idx);
			}
			for (auto& [name, indices] : groups) {
				if (indices.size() == 1) {
					independent.push_back(indices.front());
				} else {
					chunks.push_back(std::move(indices));
				}
			}
		}

		const auto offset = chunks.size();
		const auto available = numThreads > offset ? numThreads - offset : 1;
		const auto count = std::min(available, independent.size());
		chunks.resize(offset + count);
		for (std::size_t i = 0; i < independent.size(); ++i) {
			chunks[offset + i % count].push_back(independent[i]);
		}
		return chunks;
	}

	/**
	 * @brief Calculates the total byte size of all files contained within the index chunks.
	 *
	 * Iterates through each chunk of file indices, queries the filesystem using `stat`,
	 * and accumulates the file sizes for progress tracking.
	 *
	 * @param indexChunks Vector of index chunks grouping the file indices to process.
	 * @param isoFiles    Master list of files used for index resolution.
	 * @return size_t     Total size in bytes of all targeted files.
	 */
	std::size_t calculateTotalBytes(const std::vector<std::vector<int>>& indexChunks,
		const std::vector<std::string>& isoFiles) {
		std::size_t totalBytes = 0;
		for (const auto& chunk : indexChunks) {
			for (int idx : chunk) {
				posix::Stat st;
				if (posix::stat(isoFiles[idx - 1].c_str(), &st) == 0) {
					totalBytes += st.st_size;
				}
			}
		}
		return totalBytes;
	}

	/**
	 * @brief Enqueues file operation tasks into the static thread pool and waits
	 *        for completion.
	 *
	 * Distributes the provided @p indexChunks across the pool, invoking
	 * `executeFileOperationChunk` for each chunk with the shared @p options and
	 * @p progress state, then blocks until every submitted future completes.
	 *
	 * @param pool        Reference to the static thread pool instance.
	 * @param indexChunks Grouped index chunks of files to process.
	 * @param options     Immutable operation configuration (paths, flags).
	 * @param progress    Shared mutable progress counters and output-path collection.
	 */
	void executeFileOperations(ThreadPool& pool,
		const std::vector<std::vector<int>>& indexChunks,
		const FileOperationOptions& options,
		FileOperationProgress& progress) {
		WorkerGroup<void> batchExecution(pool, indexChunks.size());

		for (const auto& chunk : indexChunks) {
			batchExecution.submit([&chunk, &options, &progress]() {
				executeFileOperationChunk(options, chunk, progress);
			});
		}

		batchExecution.wait();
	}

	/**
	 * @brief Compute a target chunk count for interactive file operations.
	 *
	 * Apply the operation cap and pool size before imposing a two-chunk
	 * target floor. Grouping by filename can change the final chunk count.
	 *
	 * @param[in] taskCount Number of selected file indices to process.
	 * @param[in] isDelete  True when executing a `rm` operation; false for `cp` or `mv`.
	 * @param[in] poolSize  Total number of threads available in the shared pool.
	 * @return Scheduling target, independent of the actual number of pool workers.
	 */
	std::size_t computeTargetThreadCount(std::size_t taskCount, bool isDelete, std::size_t poolSize) {
		const std::size_t cap = isDelete ? GlobalThreadCaps::RM_THREAD_CAP : GlobalThreadCaps::CPMV_THREAD_CAP;
		return std::max(std::size_t(2), std::min({taskCount, cap, poolSize}));
	}
} // namespace

/**
 * @brief Handles bulk copy, move, or remove operations with threading and progress visualization.
 *
 * Orchestrates the lifecycle of filesystem operations (`cp`, `mv`, `rm`) on selected
 * image files, from user confirmation and destination selection through multi-threaded
 * execution and database synchronization.
 *
 * @par Workflow
 * 1. **Input parsing:** Tokenizes the user string to map selections onto the master ISO list.
 * 2. **Pre-processing & validation:** Determines thread caps and triggers destination selection/confirmation.
 * 3. **Progress estimation:** Computes total byte size and task counts, scaling by destination count if needed.
 * 4. **Execution:** Spawns a progress bar thread and distributes workloads into the thread pool.
 * 5. **Post-processing & cleanup:** Cleans up signals, joins threads, and triggers database sync if required.
 *
 * @param[in]     input           Raw user input string (indices, ranges, or keywords).
 * @param[in]     isoFiles        Master list of files used for index mapping.
 * @param[in]     process         Operation type string: "cp", "mv", or "rm".
 * @param[out]    resetFilterAfterOperation Set to false if no tasks were successfully processed.
 * @param[in,out] filterHistory   Indicates if the current file list is a filtered view.
 * @param[out]    verbose         Toggle for detailed per-file progress output; receives user prompt answers.
 */
void processInputForCpMvRm(const std::string& input,
	const std::vector<std::string>& isoFiles,
	const std::string& process,
	bool& resetFilterAfterOperation, bool& filterHistory,
	bool& verbose) {
	setupSignalHandlerCancellations();

	const bool isDelete = process == "rm";
	const auto op = isDelete ? FileOperation::Remove :
		process == "mv" ? FileOperation::Move : FileOperation::Copy;

	std::unordered_set<int> processedIndices;
	tokenizeInput(input, isoFiles, processedIndices);

	if (processedIndices.empty()) {
		resetFilterAfterOperation = false;
		return;
	}

	ThreadPool& pool = getStaticThreadPool();
	const std::size_t numThreads = computeTargetThreadCount(processedIndices.size(), isDelete, pool.threadCount());
	std::vector<std::vector<int>> indexChunks = groupFilesIntoChunksForCpMvRm(processedIndices, isoFiles, numThreads, isDelete);

	FileOperationOptions options{isoFiles, {}, op};
	const bool accepted = promptForFileOperation(options, indexChunks, resetFilterAfterOperation, filterHistory);
	GlobalState::g_operationCancelled.store(false);
	verboseResults.clearInputErrors();
	if (!accepted) {
		return;
	}

	protectTransferSources(options, processedIndices);

	const auto destinations = 1 + std::ranges::count(options.destinationInput, ';');
	const auto totalTasks = processedIndices.size() * destinations;
	const auto totalBytes = calculateTotalBytes(indexChunks, isoFiles) * destinations;

	BatchProgress bar(ProgressMode::FileOperation, process, totalTasks, totalBytes, verbose);
	auto& r = bar.results;
	std::vector<std::string> importableDestPaths;
	std::mutex destPathsMutex;

	FileOperationProgress progress{r.completedBytes,    r.completedTasks, r.failedTasks,
		importableDestPaths, destPathsMutex,   &r.cancelledTasks};
	executeFileOperations(pool, indexChunks, options, progress);

	if (r.completedTasks.load() == 0) {
		resetFilterAfterOperation = false;
	}
	bar.finish();
	if (!isDelete && !importableDestPaths.empty()) {
		saveToDatabase(importableDestPaths, nullptr);
	}
}
