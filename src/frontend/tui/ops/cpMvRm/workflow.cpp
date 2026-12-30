// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file workflow.cpp
 * @brief Processes interactive user input into copy, move and delete batches,
 *        coordinating execution, progress and result collection.
 */

/**
 * Turns a selection of ISO rows into file-operation tasks and coordinates progress reporting.
 */

module isocmd.frontend.tui.ops.cpMvRm.workflow;

import std;
import isocmd.backend.ops.shared.results;
import isocmd.backend.threadpool.workerGroup;
import isocmd.frontend.tui.ops.cpMvRm.prompt;
import isocmd.backend.platform.posix;
import isocmd.backend.infra.cancellation;
import isocmd.backend.threadpool.threadCaps;
import isocmd.backend.database.storage;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.tui.input.parsing.tokenize;
import isocmd.backend.ops.cpMvRm.engine;
import isocmd.frontend.util.output.bar.progress;
import isocmd.backend.threadpool.threadpool;

/**
 * @brief High-level processing functions for copy, move and remove operations.
 */

namespace {
	/** @brief Build the confirmation selection and distribute deletion work by count. */
	std::vector<std::vector<int>> selectionChunks(const std::unordered_set<int>& indices,
		std::size_t target) {
		std::vector<std::vector<int>> chunks(std::min(target, indices.size()));
		std::size_t slot = 0;
		for (int index : indices) {
			chunks[slot++ % chunks.size()].push_back(index);
		}
		return chunks;
	}

	/** @brief Treat each equal-filename group as one indivisible transfer. */
	struct TransferGroup {
		std::vector<int> indices;
		std::size_t bytes = 0;
	};

	/** @brief Largest groups first, with job count breaking ties for empty files. */
	void balanceTransfers(std::vector<TransferGroup>& groups, std::vector<std::vector<int>>& chunks,
		std::size_t target) {
		std::ranges::sort(groups, std::greater{}, &TransferGroup::bytes);
		chunks.clear();
		chunks.resize(std::min(target, groups.size()));
		using Load = std::tuple<std::size_t, std::size_t, std::size_t>;
		std::priority_queue<Load, std::vector<Load>, std::greater<>> loads;
		for (std::size_t i = 0; i < chunks.size(); ++i) {
			loads.emplace(0, 0, i);
		}
		for (const auto& group : groups) {
			const auto [bytes, jobs, slot] = loads.top();
			loads.pop();
			auto& chunk = chunks[slot];
			chunk.insert(chunk.end(), group.indices.begin(), group.indices.end());
			loads.emplace(bytes + group.bytes, jobs + group.indices.size(), slot);
		}
	}

	/** @brief Reuse progress metadata to distribute transfers after confirmation. */
	std::size_t prepareChunks(std::vector<std::vector<int>>& chunks,
		const std::vector<std::string>& files, std::size_t target, bool isDelete) {
		std::size_t total = 0;
		std::vector<TransferGroup> groups;
		std::unordered_map<std::string_view, std::size_t> names;
		for (int index : chunks | std::views::join) {
			const auto& path = files[index - 1];
			posix::Stat st{};
			const bool eligible = posix::lstat(path.c_str(), &st) == 0 &&
				(isDelete ? !posix::isSymlink(st.st_mode) : posix::isRegular(st.st_mode));
			const auto bytes = eligible ? std::size_t(st.st_size) : 0;
			total += bytes;
			if (isDelete || target == 1) {
				continue;
			}
			const auto name = std::string_view(path).substr(path.find_last_of('/') + 1);
			const auto [it, added] = names.try_emplace(name, groups.size());
			if (added) {
				groups.emplace_back();
			}
			auto& group = groups[it->second];
			group.indices.push_back(index);
			group.bytes += bytes;
		}
		if (!groups.empty()) {
			balanceTransfers(groups, chunks, target);
		}
		return total;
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
	auto indexChunks = selectionChunks(processedIndices, isDelete ? numThreads : 1);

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
	const auto totalBytes = prepareChunks(indexChunks, isoFiles, numThreads, isDelete) * destinations;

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
		saveToDatabase(importableDestPaths);
	}
}
