// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file pending.cpp
 * @brief Staging and reconciliation of selections across list views.
 */

module isocmd.frontend.tui.selection.pending;

import std;
import isocmd.backend.selection.state;
import isocmd.frontend.tui.input.parsing.indices;

namespace select_shared {
	namespace pending {
		namespace {
			/**
			 * @brief One parsed pending token: "N" or "A-B", with an optional trailing '^'.
			 */
			struct IndexToken {
				std::size_t lo     = 0;
				std::size_t hi     = 0;
				bool   source = false; /**< '^' suffix: indices refer to the source list */
			};

			/**
			 * @brief A caret selects the source list; numeric validation is shared with tokenizeInput.
			 */
			bool parseIndexToken(std::string_view token, IndexToken& out) {
				out = {};
				const bool source = !token.empty() && token.back() == '^';
				if (source) {
					token.remove_suffix(1);
				}
				int lo = 0, hi = 0;
				if (index_parsing::parseIndexRange(token, lo, hi) != index_parsing::ParseResult::Ok) {
					return false;
				}
				out = {static_cast<std::size_t>(lo), static_cast<std::size_t>(hi), source};
				return true;
			}
		} // namespace

		/** @brief Resolve staged indices in source order without indexing the full list. */
		static std::vector<std::size_t> stagedIndices(const std::vector<std::string>& paths,
			const std::vector<std::string>& source) {
			if (paths.size() == 1) {
				const auto it = std::find(source.begin(), source.end(), paths.front());
				if (it == source.end()) {
					return {};
				}
				return {static_cast<std::size_t>(it - source.begin()) + 1};
			}

			std::unordered_set<std::string_view> wanted(paths.begin(), paths.end(), paths.size());
			std::vector<std::size_t> indices;
			indices.reserve(wanted.size());
			const auto collect = [&](auto possible) {
				for (std::size_t i = 0; i < source.size() && !wanted.empty(); ++i) {
					if (possible(source[i]) && wanted.erase(source[i])) {
						indices.push_back(i + 1);
					}
				}
			};

			// Reject most misses cheaply on large, sparsely selected lists.
			// Hash collisions still go through the exact path check above.
			constexpr std::size_t bits = 16384;
			if (source.size() >= 1024 && wanted.size() <= std::min(bits / 4, source.size() / 8)) {
				std::bitset<bits> present;
				const auto slot = [](std::string_view path) { return std::hash<std::string_view>{}(path) % bits; };
				for (auto path : wanted) {
					present.set(slot(path));
				}
				collect([&](std::string_view path) { return present.test(slot(path)); });
			} else {
				collect([](std::string_view) { return true; });
			}
			return indices;
		}

		/**
		 * @brief Resolves pending paths to sorted, unique one-based list indices.
		 *
		 * When a path occurs more than once in the source list, its first index wins.
		 * Unmatched paths are omitted from the result.
		 *
		 * @param paths Pending paths to resolve.
		 * @param source Reference list defining the indices.
		 * - @p prune Remove unmatched paths from paths when true; otherwise leave it unchanged.
		 * @return Sorted, deduplicated indices of matching paths.
		 */
		std::vector<std::size_t> resolveIndices(std::vector<std::string> &paths,
			const std::vector<std::string> &source, bool prune) {
			if (paths.empty()) {
				return {};
			}
			auto indices = stagedIndices(paths, source);
			if (!prune || indices.size() == paths.size() || &paths == &source) {
				return indices;
			}
			if (indices.empty()) {
				paths.clear();
				return indices;
			}

			// Borrow from the stable source while compacting staged paths in selection order.
			std::unordered_set<std::string_view> found;
			found.reserve(indices.size());
			for (auto index : indices) {
				found.insert(source[index - 1]);
			}
			std::erase_if(paths, [&](const auto& path) { return !found.contains(path); });
			return indices;
		}

		/**
		 * @brief Compresses consecutive indices into inclusive range tokens.
		 *
		 * @param idx Indices in ascending order, normally sorted and deduplicated.
		 * @return Individual indices or range strings (e.g. 1-3, 5).
		 */
		std::vector<std::string> compressRuns(const std::vector<std::size_t> &idx) {
			std::vector<std::string> out;
			for (std::size_t i = 0; i < idx.size();) {
				std::size_t j = i;
				while (j + 1 < idx.size() && idx[j + 1] == idx[j] + 1) {
					++j;
				}
				out.push_back(i == j ? std::to_string(idx[i])
				                     : std::to_string(idx[i]) + "-" + std::to_string(idx[j]));
				i = j + 1;
			}
			return out;
		}

		/**
		 * @brief Joins selection tokens using spaces.
		 *
		 * @param tokens Selection tokens to append in order.
		 * @return Joined string; empty if no nonempty tokens are appended.
		 */
		std::string joinTokens(const std::vector<std::string> &tokens) {
			std::string s;
			for (const auto &t : tokens) {
				if (!s.empty()) {
					s += ' ';
				}
				s += t;
			}
			return s;
		}

		/**
		 * @brief Stages valid selections appearing before the first semicolon.
		 *
		 * Rejects input without a semicolon or containing a slash. Invalid tokens
		 * and ranges with out-of-bounds endpoints are ignored. Paths are appended
		 * in selection order without introducing duplicates into the pending list.
		 *
		 * @param inputString Selection input containing a semicolon.
		 * @param paths Existing pending paths, extended with valid new selections.
		 * @param hasPendingSelection Set to true when a nonempty pending list remains.
		 * @param needsScreenClear Set to true when a nonempty pending list remains.
		 * @param viewList Current visible selection list.
		 * @param sourceList Source list used for tokens with a trailing caret.
		 * @return True if staging input is accepted and pending paths remain,
		 *         even if no new paths were added; false otherwise.
		 */
		bool stagePending(const std::string &inputString, std::vector<std::string> &paths,
			bool &hasPendingSelection, bool &needsScreenClear,
			const std::vector<std::string> &viewList,
			const std::vector<std::string> &sourceList) {
			const std::size_t semi = inputString.find(';');
			if (semi == std::string::npos || inputString.find('/') != std::string::npos) {
				return false;
			}

			std::istringstream iss(inputString.substr(0, semi));
			std::unordered_set<std::string> seen(paths.begin(), paths.end());

			std::string tok;
			while (iss >> tok) {
				IndexToken t;
				if (!parseIndexToken(tok, t)) {
					continue;
				}

				const std::vector<std::string> &list = t.source ? sourceList : viewList;

				// Match tokenizeInput(): reject the entire token if either
				// endpoint exceeds the available list size.
				if (t.lo > list.size() || t.hi > list.size()) {
					continue;
				}

				for (std::size_t n = t.lo;; ++n) {
					const std::string &path = list[n - 1];
					if (seen.insert(path).second) {
						paths.push_back(path);
					}

					if (n == t.hi) {
						break;
					}
				}
			}

			if (paths.empty()) {
				return false;
			}
			hasPendingSelection = true;
			needsScreenClear = true;
			return true;
		}
	} // namespace pending
} // namespace select_shared

/**
 * @brief Projects the staged ISO selection onto the display state
 * (@c state.pendingIndices and @c state.hasPendingSelection) as 1-based SOURCE indices merged
 * into ranges, for the "Pending Indices" line. Does not prune staged paths.
 *
 * Called by @c loadAndDisplayIso and @c loadAndDisplayMountedISOs right
 * before they print (under the ISO list store lock), i.e. against the final,
 * reloaded and sorted list. Keep the previous display during import or
 * while a temporarily empty source still has staged paths.
 *
 * @param state Selection and refresh state for the current ISO list.
 * @param importRunning     True while a background import is rebuilding the list;
 *                          the last good display is kept then.
 * @return true if an ISO select screen owns the selection (the display state
 *         is managed here); false if none is active, in which case the caller
 *         handles its own pending state.
 */
bool syncIsoPendingDisplay(SelectionViewState& state, bool importRunning) {
	if (!state.isoPending.source) {
		return false;
	}
	auto& selection = state.isoPending;
	if (importRunning) {
		return true;
	}
	// A momentarily empty source list right after an import is still being
	// repopulated; keep the last good display. (Vanished paths are pruned by "P".)
	if (selection.source->empty() && !selection.paths.empty()) {
		return true;
	}
	state.pendingIndices =
		select_shared::pending::compressRuns(select_shared::pending::resolveIndices(selection.paths, *selection.source, false));
	state.hasPendingSelection = !state.pendingIndices.empty();
	return true;
}
