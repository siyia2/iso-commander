// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.core.cancellation;
import isocmd.search.backend.isoTraversal;
import isocmd.search.backend.searchObservers;

/** @brief Counts regular files and emits progress at the existing reporting interval. */
static void reportIsoTraversalProgress(const std::filesystem::directory_entry& entry,
                                       std::atomic<std::size_t>& totalFiles,
                                       bool collectDetails, const SearchObservers& observers) {

	if (!collectDetails || !entry.is_regular_file()) return;

	std::uint64_t val = totalFiles.fetch_add(1, std::memory_order_relaxed) + 1;
	if (val % 100 == 0 && observers.progress) observers.progress(val);

}

/** @brief Traverses ISO files without formatting output or managing terminal state. */
void discoverIsoFiles(const std::filesystem::path& path, std::vector<std::string>& isoFiles,
              std::atomic<std::size_t>& totalFiles, std::mutex& traverseFilesMutex,
              int maxDepth, bool collectDetails, const SearchObservers& observers) {

	const std::size_t BATCH_SIZE = 100;
	std::vector<std::string> localIsoFiles;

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
				if (observers.cancelled) observers.cancelled();
				break;
			}

			if (maxDepth >= 0 && it.depth() > maxDepth) {
				it.disable_recursion_pending();
				continue;
			}

			const auto& entry = *it;

			reportIsoTraversalProgress(entry, totalFiles, collectDetails, observers);

			if (!entry.is_regular_file()) continue;

			const auto& filePath = entry.path();

			if (!iequals(filePath.extension().string(), ".iso")) continue;

			localIsoFiles.push_back(filePath.string());

			if (localIsoFiles.size() >= BATCH_SIZE) {
				std::lock_guard<std::mutex> lock(traverseFilesMutex);
				isoFiles.insert(isoFiles.end(), localIsoFiles.begin(), localIsoFiles.end());
				localIsoFiles.clear();
			}
		}

		if (!localIsoFiles.empty()) {
			std::lock_guard<std::mutex> lock(traverseFilesMutex);
			isoFiles.insert(isoFiles.end(), localIsoFiles.begin(), localIsoFiles.end());
		}

	} catch (const std::filesystem::filesystem_error& e) {
		if (collectDetails && observers.error) observers.error(path.string(), e.what());
	}

}
