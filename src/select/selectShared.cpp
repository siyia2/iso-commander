// SPDX-License-Identifier: GPL-3.0-or-later

// Shared selection state, pending index parsing and terminal prompt helpers.

import std;
import isocmd.core.uiState;
import isocmd.input.promptCompletion;
import isocmd.select.selectShared;

/// Shared pending ISO selection state.
IsoPending g_isoPending;

/** @brief Installs the custom line-editor keybindings used during selection. */
LineEditorKeybindingGuard::LineEditorKeybindingGuard() {

	setup_custom_keybindingsForSelect();

}

/** @brief Resets selection keybindings and clears retained pending editor text. */
LineEditorKeybindingGuard::~LineEditorKeybindingGuard() {

	reset_custom_keybindingsForSelect();
	RetainAndRestoreLineEditorBuffer::g_editorPendingText.clear();

}

/** @brief Reinstalls the custom selection keybindings after a temporary reset. */
void LineEditorKeybindingGuard::restore() {

	setup_custom_keybindingsForSelect();

}

/**
 * @brief Restores the previous ISO-list state unless the unmount check succeeds.
 *
 * Always clears the global filtering indicator when leaving the guarded scope.
 */
IsoListStateGuard::~IsoListStateGuard() {

	if (!isUnmountCheck_()) {
		isAtISOList_.store(wasAtList_, std::memory_order_release);
	}

	GlobalState::g_filteringIndicator.store(false, std::memory_order_release);

}

namespace select_shared {

	namespace term {

		/** @brief Moves the cursor up one row, returns to column one and clears the row. */
		void rewindToPromptRow() {

			std::cout << "\033[1A\r\033[K";

		}

	} // namespace term

	namespace pending {

		/**
		 * @brief Parses a strictly positive decimal integer without leading zeros.
		 *
		 * Rejects empty input, nondigit characters and values outside the int range.
		 *
		 * @param view Input token to parse.
		 * @param value Receives the parsed integer on success.
		 * @return True if the entire token is a valid positive integer.
		 */
		bool parsePositiveInt(std::string_view view, int &value) {

			if (view.empty() || view.front() == '0') {
				return false;
			}

			const bool allDigits = std::all_of(view.begin(), view.end(),
			                                   [](unsigned char ch) { return std::isdigit(ch) != 0; });
			if (!allDigits) {
				return false;
			}

			const auto [endPtr, error] = std::from_chars(view.data(), view.data() + view.size(), value);
			return error == std::errc{} && endPtr == view.data() + view.size();

		}

		/**
		 * @brief Parses a one-based index or inclusive index range.
		 *
		 * A trailing caret selects the source list rather than the current view.
		 * Reversed ranges are normalized; malformed tokens are rejected.
		 * List bounds are checked separately by the caller.
		 *
		 * @param token Selection token (e.g. 3, 2-5 or 2-5^).
		 * @param out Receives the normalized endpoints and source-list flag;
		 *            reset to its default state on failure.
		 * @return True if the token is syntactically valid.
		 */
		bool parseIndexToken(std::string_view token, IndexToken &out) {

			out = {};

			const bool hasSourceSuffix = !token.empty() && token.back() == '^';
			if (hasSourceSuffix) {
				token.remove_suffix(1);
			}

			if (token.empty()) {
				return false;
			}

			const std::size_t firstDash = token.find('-');
			const bool hasMultipleDashes = firstDash != std::string_view::npos &&
			                               token.find('-', firstDash + 1) != std::string_view::npos;
			if (hasMultipleDashes) {
				return false;
			}

			int lo = 0;
			int hi = 0;

			if (firstDash == std::string_view::npos) {
				if (!parsePositiveInt(token, lo)) {
					return false;
				}
				hi = lo;
			} else {
				const std::string_view left = token.substr(0, firstDash);
				const std::string_view right = token.substr(firstDash + 1);
				if (!parsePositiveInt(left, lo) || !parsePositiveInt(right, hi)) {
					return false;
				}
			}

			if (lo > hi) {
				std::swap(lo, hi);
			}

			out.source = hasSourceSuffix;
			out.lo = static_cast<std::size_t>(lo);
			out.hi = static_cast<std::size_t>(hi);
			return true;

		}

		/**
		 * @brief Resolves pending paths to sorted, unique one-based list indices.
		 *
		 * When a path occurs more than once in the source list, its first index wins.
		 * Unmatched paths are omitted from the result.
		 *
		 * @param paths Pending paths to resolve.
		 * @param source Reference list defining the indices.
		 * @param prune Remove unmatched paths from paths when true; otherwise leave it unchanged.
		 * @return Sorted, deduplicated indices of matching paths.
		 */
		std::vector<std::size_t> resolveIndices(std::vector<std::string> &paths,
		                                   const std::vector<std::string> &source, bool prune) {

			if (paths.empty())
			    return {};
			std::unordered_map<std::string_view, std::size_t> indexOf;
			indexOf.reserve(source.size());
			for (std::size_t i = 0; i < source.size(); ++i)
			    indexOf.emplace(source[i], i + 1); // first occurrence wins

			std::vector<std::size_t> idx;
			idx.reserve(paths.size());

			if (prune) {
				std::vector<std::string> kept;
				kept.reserve(paths.size());
				for (auto &p : paths) {
					const auto it = indexOf.find(p);
					if (it == indexOf.end())
					    continue;
					idx.push_back(it->second);
					kept.push_back(std::move(p));
				}
				paths = std::move(kept);
			} else {
				for (const auto &p : paths) {
					const auto it = indexOf.find(p);
					if (it != indexOf.end())
					    idx.push_back(it->second);
				}
			}

			std::sort(idx.begin(), idx.end());
			idx.erase(std::unique(idx.begin(), idx.end()), idx.end());
			return idx;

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
				while (j + 1 < idx.size() && idx[j + 1] == idx[j] + 1)
				    ++j;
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
				if (!s.empty())
				    s += ' ';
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
		 * @param hasPendingProcess Set to true when a nonempty pending list remains.
		 * @param needsClrScrn Set to true when a nonempty pending list remains.
		 * @param viewList Current visible selection list.
		 * @param sourceList Source list used for tokens with a trailing caret.
		 * @return True if staging input is accepted and pending paths remain,
		 *         even if no new paths were added; false otherwise.
		 */
		bool stagePending(const std::string &inputString, std::vector<std::string> &paths,
		                  bool &hasPendingProcess, bool &needsClrScrn,
		                  const std::vector<std::string> &viewList,
		                  const std::vector<std::string> &sourceList) {

			const std::size_t semi = inputString.find(';');
			if (semi == std::string::npos || inputString.find('/') != std::string::npos)
			    return false;

			std::istringstream iss(inputString.substr(0, semi));
			std::unordered_set<std::string> seen(paths.begin(), paths.end());

			std::string tok;
			while (iss >> tok) {
				IndexToken t;
				if (!parseIndexToken(tok, t))
				    continue;

				const std::vector<std::string> &list = t.source ? sourceList : viewList;

				// Match tokenizeInput(): reject the entire token if either
				// endpoint exceeds the available list size.
				if (t.lo > list.size() || t.hi > list.size())
				    continue;

				for (std::size_t n = t.lo;; ++n) {
					const std::string &path = list[n - 1];
					if (seen.insert(path).second)
					    paths.push_back(path);

					if (n == t.hi)
					    break;
				}
			}

			if (paths.empty())
			    return false;
			hasPendingProcess = true;
			needsClrScrn = true;
			return true;

		}

	} // namespace pending

	namespace select_common {

		/**
		 * @brief Identifies a filter command by its leading slash.
		 *
		 * @param input User input to inspect.
		 * @return True if the input is nonempty and begins with a slash.
		 */
		bool isFilterCommand(const std::string &input) {

			return !input.empty() && input[0] == '/';

		}

	} // namespace select_common

} // namespace select_shared
