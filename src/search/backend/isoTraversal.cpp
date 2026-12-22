// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file isoTraversal.cpp
 * @brief ISO directory traversal, depth limits and cancellation checks.
 */

module isocmd.search.backend.isoTraversal;

import std;
import isocmd.infra.cancellation;
import isocmd.search.backend.searchObservers;

/**
 * @brief Traverses ISO files without formatting output or managing terminal state.
 */
void discoverIsoFiles(const std::filesystem::path& path, std::vector<std::string>& isoFiles,
	std::atomic<std::size_t>& totalFiles, std::mutex& traverseFilesMutex,
	int maxDepth, bool collectDetails, const SearchObservers& observers) {

	const std::size_t BATCH_SIZE = 100;
	std::vector<std::string> localIsoFiles;
	SearchFileCounter fileCounter(totalFiles, observers);

	auto iequals = [](const std::string_view& a, const std::string_view& b) {

		return std::equal(a.begin(), a.end(), b.begin(), b.end(),
			[](unsigned char a, unsigned char b) {

				return std::tolower(a) == std::tolower(b);

			});

	};

	try {
		auto options = std::filesystem::directory_options::none;
		for (auto it = std::filesystem::recursive_directory_iterator(path, options);
			it != std::filesystem::recursive_directory_iterator(); ++it) {

			if (GlobalState::g_operationCancelled.load()) {
				fileCounter.flush();
				if (observers.cancelled) observers.cancelled();
				break;
			}

			if (maxDepth >= 0 && it.depth() > maxDepth) {
				it.disable_recursion_pending();
				continue;
			}

			const auto& entry = *it;

			if (!entry.is_regular_file()) continue;
			if (collectDetails) fileCounter.recordFile();

			const auto& filePath = entry.path();

			if (!iequals(filePath.extension().string(), ".iso")) continue;

			localIsoFiles.push_back(filePath.string());

			if (localIsoFiles.size() >= BATCH_SIZE) {
				std::lock_guard<std::mutex> lock(traverseFilesMutex);
				isoFiles.insert(isoFiles.end(), std::make_move_iterator(localIsoFiles.begin()),
					std::make_move_iterator(localIsoFiles.end()));
				localIsoFiles.clear();
			}
		}

		if (!localIsoFiles.empty()) {
			std::lock_guard<std::mutex> lock(traverseFilesMutex);
			isoFiles.insert(isoFiles.end(), std::make_move_iterator(localIsoFiles.begin()),
				std::make_move_iterator(localIsoFiles.end()));
		}

	} catch (const std::filesystem::filesystem_error& e) {
		fileCounter.flush();
		if (collectDetails && observers.error) observers.error(path.string(), e.what());
	}
	fileCounter.flush();

}
