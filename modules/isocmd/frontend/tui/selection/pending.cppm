// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file pending.cppm
 * @brief Pending selections across pages and filtered lists.
 */

export module isocmd.frontend.tui.selection.pending;

import std;
import isocmd.backend.selection.state;

export {
	namespace select_shared {
		/**
		 * Store staged selections as paths, not row numbers, so sorting, filtering
		 * and refreshes cannot change which files are selected. Bare numbers refer
		 * to visible rows; a '^' suffix refers to the source list. P resolves paths
		 * against the current source list and drops missing paths. The displayed
		 * pending indices are reused while source identity and revisions match.
		 */
		namespace pending {
			/**
			 * @brief Maps staged paths to sorted, unique 1-based indices in @p source.
			 *        Returns immediately when nothing is staged (no lookup map is built).
			 * @param prune If true, paths that are not in @p source are erased from
			 *              @p paths; otherwise @p paths is left untouched (display use,
			 *              where @p source may be momentarily stale).
			 */
			std::vector<std::size_t> resolveIndices(std::vector<std::string>& paths,
				const std::vector<std::string>& source,
				bool prune);

			/**
			 * @brief {1,2,3,7,9,10} -> {"1-3","7","9-10"}
			 */
			std::vector<std::string> compressRuns(const std::vector<std::size_t>& idx);

			/**
			 * @brief Joins selection tokens using spaces.
			 */
			std::string joinTokens(const std::vector<std::string>& tokens);

			/**
			 * @brief Stages semicolon-terminated selections ("3 5-9 12^;") as paths.
			 *
			 * Recognizes input containing a semicolon and no forward slash. Tokens before
			 * the first semicolon are parsed using the same strict numeric validation rules
			 * as @c tokenizeInput(): leading-zero indices, malformed tokens, and integer
			 * overflow are rejected. Bare numbers index @p viewList (what is on screen),
			 * while numbers with a trailing '^' index @p sourceList. Descending ranges are
			 * accepted, but an entire range is rejected if either endpoint exceeds the
			 * selected list's size. Valid indices are expanded into paths; new paths are
			 * appended in input order, and paths already staged are not duplicated.
			 *
			 * @return true when the input is accepted as staging syntax and the pending
			 *         queue is non-empty; false when it should go down the normal command
			 *         path.
			 */
			bool stagePending(const std::string& inputString,
				std::vector<std::string>& paths,
				bool& hasPendingSelection,
				bool& needsScreenClear,
				const std::vector<std::string>& viewList,
				const std::vector<std::string>& sourceList);

			/**
			 * @brief Resets the session-owned pending selection for the lifetime of one
			 * selectForIsoFiles() call, so the
			 * loaders only treat pending as path-based while an ISO select screen is
			 * active (see syncIsoPendingDisplay).
			 */
			struct IsoPendingScope {
				PendingIsoSelection& pending;

				/**
				 * @brief Associate staged selections with their source paths for this list session.
				 */
				IsoPendingScope(PendingIsoSelection& selection, const std::vector<std::string>* source)
					: pending(selection) {
					pending = {};
					pending.source = source;
				}

				/**
				 * @brief Release the session's pending selection state.
				 */
				~IsoPendingScope() {
					pending = {};
					pending.source = nullptr;
				}

				/**
				 * @brief Disallow copy construction of this IsoPendingScope instance.
				 */
				IsoPendingScope(const IsoPendingScope&) = delete;

				/**
				 * @brief Disallow copy assignment of this IsoPendingScope instance.
				 */
				IsoPendingScope& operator=(const IsoPendingScope&) = delete;
			};
		} // namespace pending
	} // namespace select_shared

	/** @brief Refresh or reuse the staged selection display projection. */
	void refreshPendingDisplay(SelectionViewState& state, const std::vector<std::string>& source,
		std::uint64_t sourceRevision = 0);

	/**
	 * @brief While an ISO select screen is active, projects its staged selection (held as
	 * paths) onto pendingIndices as source indices, merged into ranges, against the
	 * list as it is right now. Returns false when no select screen is active, so
	 * the caller manages its own pending state. Called by the ISO / mounted-ISO
	 * loaders right before they print.
	 */
	bool syncIsoPendingDisplay(SelectionViewState& state, bool importRunning,
		std::uint64_t sourceRevision = 0);
}
