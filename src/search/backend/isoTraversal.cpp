// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file isoTraversal.cpp
 * @brief ISO directory traversal, depth limits and cancellation checks.
 */

module isocmd.search.backend.isoTraversal;

import std;
import isocmd.util.directoryScan;
import isocmd.infra.cancellation;
import isocmd.search.backend.searchObservers;

bool hasIsoExtension(const std::filesystem::path& path) {
	const auto ext = path.extension();
	return std::ranges::equal(ext.native(), std::string_view(".iso"), {}, [](unsigned char ch) {
		return std::tolower(ch);
	});
}

/**
 * @brief Traverses ISO files without formatting output or managing terminal state.
 */
void discoverIsoFiles(const std::filesystem::path& path, std::vector<std::string>& isoFiles,
	std::atomic<std::size_t>& totalFiles, std::mutex& traverseFilesMutex,
	int maxDepth, bool collectDetails, const SearchObservers& observers) {

	const std::size_t BATCH_SIZE = 100;
	std::vector<std::string> localIsoFiles;
	SearchFileCounter fileCounter(totalFiles, observers);

	auto publish = [&] {
		std::lock_guard lock(traverseFilesMutex);
		isoFiles.append_range(std::views::as_rvalue(localIsoFiles));
		localIsoFiles.clear();
	};

	directory_scan::Tree scan(path);
	for (; scan; scan.advance()) {
		if (GlobalState::g_operationCancelled.load()) {
			fileCounter.flush();
			if (observers.cancelled) observers.cancelled();
			break;
		}
		if (scan.beyondDepth(maxDepth) || !scan.regularFile()) continue;
		if (collectDetails) fileCounter.recordFile();
		const auto& filePath = scan.entry().path();
		if (!hasIsoExtension(filePath)) continue;
		localIsoFiles.push_back(filePath.string());
		if (localIsoFiles.size() >= BATCH_SIZE) publish();
	}
	if (scan.error) {
		fileCounter.flush();
		if (collectDetails && observers.error) observers.error(path.string(), scan.error->what());
	} else if (!localIsoFiles.empty()) publish();
	fileCounter.flush();

}
