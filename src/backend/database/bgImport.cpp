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
import isocmd.backend.search.traversal;
import isocmd.backend.threadpool.threadpool;
import isocmd.backend.text.strings;

namespace {
	/** @brief One independently scheduled tree or direct-files-only scan. */
	struct ImportRoot {
		SearchGroup group;
		int depth;
	};

	using Roots = std::vector<ImportRoot>;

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

	/** @brief Take the next sorted root and remove its grouping separator. */
	std::string takeRoot(std::set<std::string>& paths) {
		auto node = paths.extract(paths.begin());
		auto& path = node.value();
		if (path.size() > 1) {
			path.pop_back();
		}
		return std::move(path);
	}

	/** @brief Widen only repeated three-component prefixes and retain explicit descendants. */
	Roots planImports(std::set<std::string> paths) {
		Roots result;
		while (!paths.empty()) {
			const auto& first = *paths.begin();
			const auto next = std::next(paths.begin());
			const auto prefix = thirdSlashPrefix(first);
			// Trailing separators make each subtree contiguous and exclude similarly named peers.
			if (next == paths.end() || !next->starts_with(prefix)) {
				result.push_back({{takeRoot(paths), {}}, -1});
			} else if (std::ranges::count(prefix, '/') <= 3) {
				result.push_back({{takeRoot(paths), {}}, 0});
			} else {
				SearchGroup group{std::string(prefix), {}};
				if (first == group.root) {
					paths.erase(paths.begin());
				}
				while (!paths.empty() && paths.begin()->starts_with(group.root)) {
					group.descendants.insert(takeRoot(paths));
				}
				group.root.pop_back();
				result.push_back({std::move(group), -1});
			}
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
		return planImports(std::move(paths));
	}

	/** @brief Workers claim the next available scan group after finishing their current group. */
	void importFiles(WorkerCoordination& state, Roots& roots) {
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
					auto& root = roots[index];
					scanIsoGroup(std::move(root.group), files, total, mutex, root.depth, false, {});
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
		auto roots = importRoots(state->workers);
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
