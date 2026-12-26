// SPDX-License-Identifier: GPL-3.0-or-later

/** @file traversal.cpp
 * @brief Shared directory traversal and explicit descendant coverage.
 */

module isocmd.backend.search.traversal;

import std;
import isocmd.backend.text.sort;
import isocmd.backend.infra.cancellation;
import isocmd.backend.search.reporting;

namespace fs = std::filesystem;

/**
 * @brief Normalize and deduplicate search roots, grouping explicit descendants.
 *
 * Lexical ordering places parents before their descendants. Nested roots
 * remain available for separate scans within their group.
 */
std::vector<SearchGroup> groupSearchPaths(const std::vector<std::string>& inputPaths) {
	std::vector<std::string> paths;
	for (const auto& original : inputPaths) {
		auto path = fs::path(original).lexically_normal().string();
		if (path.size() > 1 && path.back() == '/') {
			path.pop_back();
		}
		paths.push_back(std::move(path));
	}
	sortStringsLexically(paths);
	paths.erase(std::unique(paths.begin(), paths.end()), paths.end());

	std::vector<SearchGroup> groups;
	std::unordered_map<std::string, std::size_t> roots;
	for (const auto& path : paths) {
		auto slash = path.rfind('/');
		bool grouped = false;
		// Preserve legacy path spelling: neither '.' nor '/' implicitly covers
		// differently spelled relative or absolute input roots.
		while (slash != std::string::npos && slash != 0) {
			if (auto it = roots.find(path.substr(0, slash)); it != roots.end()) {
				groups[it->second].descendants.insert(path);
				grouped = true;
				break;
			}
			slash = path.rfind('/', slash - 1);
		}
		if (!grouped) {
			roots.emplace(path, groups.size());
			groups.push_back({path, {}});
		}
	}
	return groups;
}

namespace {
	/** @brief Hold shared traversal settings, callbacks and file-counting state. */
	struct DirectoryScan {
		const SearchCallbacks& callbacks;
		std::atomic<std::size_t>& total;
		const std::function<void(const fs::path&)>& visit;
		int maxDepth;
		bool details;
		FileSymlinks links;

		/**
		 * @brief Visit regular files beneath one root within the depth limit.
		 *
		 * Skip recursion into pending explicit roots. Stop on cancellation or
		 * the first filesystem error, retaining visits and flushing file counts.
		 */
		void scan(const std::string& path, const std::unordered_set<std::string>& pending) const {
			SearchFileCounter counter(total, callbacks);
			try {
				for (fs::recursive_directory_iterator it(path), end; it != end; ++it) {
					if (GlobalState::g_operationCancelled.load()) {
						counter.flush();
						if (callbacks.cancelled) {
							callbacks.cancelled();
						}
						return;
					}
					const auto& entry = *it;
					if (it.depth() == maxDepth || (!pending.empty() && pending.contains(entry.path().native()))) {
						it.disable_recursion_pending();
					}
					if (links == FileSymlinks::Skip && entry.is_symlink()) {
						continue;
					}
					if (entry.is_regular_file()) {
						if (details) {
							counter.recordFile();
						}
						visit(entry.path());
					}
				}
			} catch (const fs::filesystem_error& error) {
				counter.flush();
				if (details && callbacks.error) {
					callbacks.error(path, error.what());
				}
				return;
			}
			counter.flush();
		}
	};
} // namespace

/**
 * @brief Traverse a root and its explicit descendants without redundant recursion.
 *
 * Scan pending descendants separately in lexical order, even after an ancestor
 * fails. Stop scheduling further scans if cancellation is requested.
 */
void traverseSearchGroup(SearchGroup group, const SearchCallbacks& callbacks,
	std::atomic<std::size_t>& totalFiles, const std::function<void(const fs::path&)>& visit,
	int maxDepth, bool collectDetails, FileSymlinks links) {
	const DirectoryScan scan{callbacks, totalFiles, visit, maxDepth, collectDetails, links};
	scan.scan(group.root, group.descendants);
	std::vector<std::string> remaining(group.descendants.begin(), group.descendants.end());
	sortStringsLexically(remaining);
	for (const auto& path : remaining) {
		if (GlobalState::g_operationCancelled.load()) {
			break;
		}
		group.descendants.erase(path);
		scan.scan(path, group.descendants);
	}
}
