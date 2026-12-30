// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file engine.cppm
 * @brief Filter application, committed state and list synchronization.
 */

export module isocmd.backend.filter.engine;

import std;

export {
	/**
	 * @brief The current committed filter and its source-list indices.
	 */
	struct FilteringState {
		std::vector<std::size_t> originalIndices;
		std::string query;
		bool namesOnly = false;
	};

	/**
	 * @brief Caller-owned state updated only when a non-trivial filter is committed.
	 */
	struct FilterCommitContext {
		std::vector<std::string>& files;
		bool& isFiltered;
		bool& needsScreenClear;
		std::size_t& currentPage;
		const std::vector<std::string>* sourceOverride = nullptr;
	};

	/** @brief Borrow immutable search keys for one source and display mode during a prompt. */
	struct FilterProjection {
		const std::vector<std::string>& source;
		const std::vector<std::string_view>& labels;
		const std::vector<std::string_view>& lower;
		bool namesOnly;
		bool unmountKey;
	};

	/**
	 * @brief Applies a query using the caller-selected path projection.
	 * No-match returns false; all-match returns true without changing the view.
	 */
	bool applyFilterCore(const std::string& searchString, FilterCommitContext& ctx,
		bool namesOnly, bool unmountKey, const FilterProjection* projection = nullptr);

	/**
	 * @brief Stores the current committed filter (zero or one entry).
	 */
	extern std::optional<FilteringState> activeFilter;

	/**
	 * @brief Refreshes an active filter after a list reload, preserving results.
	 *
	 * Entries already shown are kept if they still exist; newly discovered ISOs
	 * are tested using the committed query and its saved text mode.
	 * Clears the filter if nothing remains.
	 */
	void refreshFilterKeepingResults(
		const std::vector<std::string>& newGlobal,
		const std::vector<std::string>& previous,
		std::optional<FilteringState>& activeFilter,
		std::vector<std::string>& filteredFiles,
		bool& isFiltered);

	/**
	 * @brief Reorders filtered results and rebuilds indices in sorted source order.
	 */
	void refreshFilteredSourceIndices(
		const std::vector<std::string>& globalIsoFileList,
		std::optional<FilteringState>& activeFilter,
		std::vector<std::string>& filteredFiles);
}
