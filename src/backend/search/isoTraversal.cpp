// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file isoTraversal.cpp
 * @brief ISO directory traversal, depth limits and cancellation checks.
 */

module isocmd.backend.search.isoTraversal;

import std;
import isocmd.backend.infra.cancellation;
import isocmd.backend.search.traversal;
import isocmd.backend.threadpool.threadpool;
import isocmd.backend.threadpool.workerGroup;
import isocmd.backend.search.reporting;
import isocmd.backend.text.strings;

/**
 * @brief Collect ISO matches in batches to reduce contention on the result mutex.
 *
 * Uses the shared traversal engine and publishes remaining matches even when
 * a scan ends early due to an error or cancellation.
 */
static void scanIsoGroup(SearchGroup group, std::vector<std::string>& isoFiles,
	std::atomic<std::size_t>& totalFiles, std::mutex& traverseFilesMutex,
	int maxDepth, bool collectDetails, const SearchCallbacks& callbacks) {
	const std::size_t BATCH_SIZE = 100;
	std::vector<std::string> localIsoFiles;
	auto publish = [&] {
		if (localIsoFiles.empty()) {
			return;
		}
		std::lock_guard<std::mutex> lock(traverseFilesMutex);
		isoFiles.insert(isoFiles.end(), std::make_move_iterator(localIsoFiles.begin()),
			std::make_move_iterator(localIsoFiles.end()));
		localIsoFiles.clear();
	};

	traverseSearchGroup(std::move(group), callbacks, totalFiles, [&](const std::filesystem::path& filePath) {
		if (matchesExtension(filenameExtension(filePath.native()), ".iso")) {
			localIsoFiles.push_back(filePath.string());
			if (localIsoFiles.size() >= BATCH_SIZE) {
				publish();
			}
		}
	}, maxDepth, collectDetails);
	publish();
}

/**
 * @brief Scan one root for background discovery or depth-limited callers.
 *
 * A negative depth permits unlimited traversal. Disabling details skips file
 * counting and error reporting. Partial results remain available on cancellation.
 */
void discoverIsoFiles(const std::filesystem::path& path, std::vector<std::string>& isoFiles,
	std::atomic<std::size_t>& totalFiles, std::mutex& traverseFilesMutex,
	int maxDepth, bool collectDetails, const SearchCallbacks& callbacks) {
	scanIsoGroup({path.native(), {}}, isoFiles, totalFiles, traverseFilesMutex, maxDepth, collectDetails, callbacks);
}

/**
 * @brief Search explicit root groups in parallel using the shared thread pool.
 *
 * Preserves explicitly requested descendants and waits for all workers before
 * reporting the final file count. Clears the result buffer if cancelled.
 */
void discoverIsoPaths(const std::vector<std::string>& paths, std::vector<std::string>& files,
	std::atomic<std::size_t>& total, const SearchCallbacks& callbacks, int maxDepth) {
	auto groups = groupSearchPaths(paths);
	std::mutex results;
	WorkerGroup<void> jobs(getStaticThreadPool(), groups.size());
	for (auto& group : groups) {
		jobs.submit([&, group = std::move(group)]() mutable {
			scanIsoGroup(std::move(group), files, total, results, maxDepth, true, callbacks);
		});
	}
	jobs.wait();
	if (callbacks.progress && !groups.empty()) {
		callbacks.progress(total.load());
	}
	if (GlobalState::g_operationCancelled.load()) {
		files.clear();
	}
}
