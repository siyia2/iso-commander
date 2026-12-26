// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file bgImport.cpp
 * @brief Background ISO discovery and database import.
 */

/**
 * Scans saved folders and signals completion to import waiters.
 */

module isocmd.backend.database.bgImport;

import std;

import isocmd.backend.database.storage;
import isocmd.backend.config.paths;
import isocmd.backend.infra.refreshState;
import isocmd.backend.search.isoTraversal;
import isocmd.backend.threadpool.threadpool;
import isocmd.backend.text.strings;

namespace {
	using Roots = std::vector<std::string>;

	/**
	 * @brief Return the first three directory components, including the last slash.
	 */
	std::string_view thirdSlashPrefix(std::string_view path) {
		std::size_t end = 0;
		for (int level = 0; level < 3; ++level) {
			end = path.find('/', end + 1);
			if (end == path.npos) {
				return path;
			}
		}
		return path.substr(0, end + 1);
	}

	/**
	 * @brief Group deep siblings by prefix and discard shallow ancestors.
	 * In lexical order the first descendant is adjacent to its parent.
	 */
	Roots reduceRoots(std::set<std::string> paths) {
		Roots result;
		if (paths.size() > 1) {
			paths.erase("/");
		}
		while (!paths.empty()) {
			// Transfer the directory string instead of copying all roots into a second container.
			auto node = paths.extract(paths.begin());
			auto& path = node.value();
			const auto prefix = thirdSlashPrefix(path);
			const auto remaining = paths.size();
			while (!paths.empty() && thirdSlashPrefix(*paths.begin()) == prefix) {
				paths.erase(paths.begin());
			}
			if (paths.size() != remaining) {
				path.resize(prefix.size());
			}
			if (!paths.empty() && paths.begin()->starts_with(path) &&
			    std::ranges::count(std::string_view(path).substr(1), '/') <= 2) {
				continue;
			}
			result.push_back(std::move(path));
		}
		return result;
	}

	/**
	 * @brief Deduplicate normalized absolute history paths before grouping them.
	 */
	Roots importRoots(const WorkerCoordination& state) {
		std::ifstream history(GlobalState::historyFilePath);
		std::set<std::string> paths;
		std::string line;
		while (std::getline(history, line)) {
			if (state.stopImport.load()) {
				return {};
			}
			std::string_view remaining(line), path;
			while (nextSemicolonPath(remaining, path)) {
				if (!path.starts_with('/')) {
					continue;
				}
				auto normalized = normalizeIsoSearchPath(path);
				if (!normalized) {
					continue;
				}
				if (!normalized->ends_with('/')) {
					normalized->push_back('/');
				}
				paths.insert(std::move(*normalized));
			}
		}
		return reduceRoots(std::move(paths));
	}

	/** @brief Workers claim the next root immediately when their current scan ends. */
	void importFiles(WorkerCoordination& state, const Roots& roots) {
		std::vector<std::string> files;
		std::atomic<std::size_t> total{0}, next{0};
		std::mutex mutex;
		const auto limit = std::min<std::size_t>(getStaticThreadPool().threadCount(), roots.size());
		auto scan = [&] {
			state.activeWorkers.fetch_add(1, std::memory_order_relaxed);
			while (!state.stopImport.load()) {
				const auto index = next.fetch_add(1, std::memory_order_relaxed);
				if (index >= roots.size()) {
					break;
				}
				try {
					discoverIsoFiles(roots[index], files, total, mutex, -1, false);
				} catch (...) {
					// Continue with the remaining roots.
				}
			}
			state.activeWorkers.fetch_sub(1, std::memory_order_acq_rel);
		};
		std::vector<std::jthread> workers;
		workers.reserve(limit);
		while (workers.size() + 1 < limit && next.load() < roots.size()) {
			try {
				workers.emplace_back(scan);
			} catch (const std::system_error&) {
				break;
			}
		}
		scan();
		workers.clear();
		if (!state.stopImport.load() && !files.empty()) {
			saveToDatabase(files);
		}
	}
} // namespace

/**
 * @brief Publish completion after all traversal workers and database writes finish.
 */
void backgroundDatabaseImport(std::shared_ptr<RefreshState> state) {
	try {
		const auto roots = importRoots(state->workers);
		if (!roots.empty() && !state->workers.stopImport.load()) {
			importFiles(state->workers, roots);
		}
	} catch (...) {
		// Background work is best effort. Always release completion waiters.
	}
	{
		std::scoped_lock lock(state->workers.importMutex, state->workers.printMutex);
		state->workers.isImportRunning.store(false, std::memory_order_release);
	}
	state->workers.importCV.notify_all();
}
