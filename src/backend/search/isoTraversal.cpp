// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file isoTraversal.cpp
 * @brief ISO directory traversal, depth limits and cancellation checks.
 */

module isocmd.backend.search.isoTraversal;

import std;
import isocmd.backend.infra.cancellation;
import isocmd.backend.search.reporting;
import isocmd.backend.text.manipulation;

/**
 * @brief Traverses ISO files without formatting output or managing terminal state.
 */
void discoverIsoFiles(const std::filesystem::path& path, std::vector<std::string>& isoFiles,
	std::atomic<std::size_t>& totalFiles, std::mutex& traverseFilesMutex,
	int maxDepth, bool collectDetails, const SearchCallbacks& callbacks) {
	const std::size_t BATCH_SIZE = 100;
	std::vector<std::string> localIsoFiles;
	SearchFileCounter fileCounter(totalFiles, callbacks);
	auto publish = [&] {
		if (localIsoFiles.empty()) {
			return;
		}
		std::lock_guard<std::mutex> lock(traverseFilesMutex);
		isoFiles.insert(isoFiles.end(), std::make_move_iterator(localIsoFiles.begin()),
			std::make_move_iterator(localIsoFiles.end()));
		localIsoFiles.clear();
	};

	try {
		auto options = std::filesystem::directory_options::none;
		for (auto it = std::filesystem::recursive_directory_iterator(path, options);
			it != std::filesystem::recursive_directory_iterator(); ++it) {
			if (GlobalState::g_operationCancelled.load()) {
				fileCounter.flush();
				if (callbacks.cancelled) {
					callbacks.cancelled();
				}
				break;
			}

			if (maxDepth >= 0 && it.depth() > maxDepth) {
				it.disable_recursion_pending();
				continue;
			}

			const auto& entry = *it;

			if (!entry.is_regular_file()) {
				continue;
			}
			if (collectDetails) {
				fileCounter.recordFile();
			}

			const auto& filePath = entry.path();

			if (!matchesExtension(filenameExtension(filePath.native()), ".iso")) {
				continue;
			}

			localIsoFiles.push_back(filePath.string());

			if (localIsoFiles.size() >= BATCH_SIZE) {
				publish();
			}
		}
		publish();
	} catch (const std::filesystem::filesystem_error& e) {
		// A later traversal error does not invalidate matches already collected.
		publish();
		fileCounter.flush();
		if (collectDetails && callbacks.error) {
			callbacks.error(path.string(), e.what());
		}
	}
	fileCounter.flush();
}
