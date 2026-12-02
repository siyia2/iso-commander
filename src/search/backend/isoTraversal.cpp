// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.core.cancellation;
import isocmd.core.globalMutexes;
import isocmd.database.databaseOps;
import isocmd.search.ui.search;
import isocmd.threadpool.threadpool;
import isocmd.ui.display.themes;
import isocmd.ui.info.verbose;
import isocmd.util.stringManipulation;

/**
 * @brief Recursively traverses a directory to find ISO files.
 *
 * Walks the directory tree depth-first, collecting regular files with a
 * case-insensitive ".iso" extension and aggregating filesystem errors.
 * Discovered paths are appended to the shared output in batches.
 *
 * Cancellation is checked per entry; the first observation clears
 * @p uniqueErrorMessages and inserts a single "interrupted by user" notice
 * (guarded by a per-call atomic). Progress counting only runs when
 * @p promptFlag is true, throttled to one update per 100 files. Filesystem
 * errors are recorded only when @p promptFlag is true.
 *
 * @param path                Starting directory.
 * @param isoFiles            Output vector for discovered ISO paths.
 * @param uniqueErrorMessages Set of unique error messages.
 * @param totalFiles          Atomic counter of regular files processed for
 *                            progress reporting when @p promptFlag is true.
 * @param traverseFilesMutex  Protects @p isoFiles.
 * @param traverseErrorsMutex Protects @p uniqueErrorMessages.
 * @param maxDepth            Maximum recursion depth (-1 for unlimited).
 * @param promptFlag          Enables progress counting and error reporting.
 */
void traverse(const std::filesystem::path& path, std::vector<std::string>& isoFiles,
              std::unordered_set<std::string>& uniqueErrorMessages,
              std::atomic<std::size_t>& totalFiles, std::mutex& traverseFilesMutex,
              std::mutex& traverseErrorsMutex, int maxDepth, bool promptFlag) {

	const std::size_t BATCH_SIZE = 100;
	std::vector<std::string> localIsoFiles;
	std::atomic<bool> g_CancelledMessageAdded{false};

	const VerboseAndDatabaseTheme dt = getDatabaseTheme();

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
				if (!g_CancelledMessageAdded.exchange(true)) {
					std::lock_guard<std::mutex> lock(traverseErrorsMutex);
					uniqueErrorMessages.clear();

					std::string msg = "\n" + dt.yellow + "ISO search interrupted by user" + dt.reset;
					uniqueErrorMessages.insert(msg);
				}
				break;
			}

			if (maxDepth >= 0 && it.depth() > maxDepth) {
				it.disable_recursion_pending();
				continue;
			}

			const auto& entry = *it;

			if (promptFlag && entry.is_regular_file()) {
				std::uint64_t val = totalFiles.fetch_add(1, std::memory_order_relaxed) + 1;
				if (val % 100 == 0) {
					std::lock_guard<std::mutex> lock(GlobalMutexes::couNtMutex);
					std::cout << "\r" << color << "Total files processed: " << val << std::flush;
				}
			}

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
		std::string formattedError = "\n" + dt.red + "Error: " + path.string() + " - " +
		                             e.what() + dt.reset;

		if (promptFlag) {
			std::lock_guard<std::mutex> errorLock(traverseErrorsMutex);
			uniqueErrorMessages.insert(formattedError);
		}
	}

}
