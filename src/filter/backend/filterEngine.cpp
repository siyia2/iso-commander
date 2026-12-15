// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file filterEngine.cpp
 * @brief Filtering of list entries and management of matching indices.
 */

module isocmd.filter.backend.filterState;

import std;

import isocmd.filter.backend.filterQuery;

std::optional<FilteringState> activeFilter;

/**
 * @brief Collects matching source indices without copying candidate strings.
 */
static std::vector<std::size_t> collectFilterMatches(
	const std::vector<std::string>& sourceList,
	const std::string& searchString,
	bool useNameOnly,
	bool useUnmountKey)
{

	if (!useNameOnly && !useUnmountKey) return filterFilesIndices(sourceList, searchString);

	std::vector<std::string_view> derived;
	derived.reserve(sourceList.size());
	for (const auto& path : sourceList)
		derived.push_back(filterTargetView(path, useNameOnly, useUnmountKey));

	return filterViewIndices(derived, searchString);

}

/**
 * @brief Commits a non-trivial filtered result set to UI and committed filter state.
 *
 * Each commit replaces the active filter. Resets pagination,
 * requests a screen clear, replaces @c ctx.files, records original source
 * indices, and stores a new @c FilteringState in @c activeFilter.
 *
 * @param searchString  Original filter query stored for state recovery.
 * @param[in,out] ctx   Filter context updated in place.
 * @param useNameOnly   Recorded in the new @c FilteringState.
 * @param filteredFiles Matched entries moved into @c ctx.files.
 * @param matchedIndices Indices in the original source list.
 */
static void commitFilteredResults(
	const std::string& searchString,
	FilterCommitContext& ctx,
	bool useNameOnly,
	std::vector<std::string>&& filteredFiles,
	const std::vector<std::size_t>& matchedIndices)
{

	ctx.currentPage  = 0;
	ctx.needsScreenClear = true;
	ctx.files        = std::move(filteredFiles);

	// Every commit searches the original source, not the previous result.
	activeFilter.reset();

	FilteringState newState;
	newState.originalIndices = matchedIndices;
	newState.query      = searchString;
	newState.namesOnly  = useNameOnly;

	activeFilter = std::move(newState);
	ctx.isFiltered = true;

}

/**
 * @brief Executes the core filter commit: transforms source paths into
 * searchable strings (filename only, unmount keys, or raw paths), runs the
 * query, and records the result in @c activeFilter so local indices map
 * back to global database indices. Resets pagination and marks the screen for
 * refresh.
 *
 * This is the COMMIT path, run when the user presses Enter. It is separate
 * from the live preview, which never touches @c activeFilter or @c ctx.files.
 * It does no terminal output or cursor movement; the caller owns that.
 *
 * The search source is @c ctx.sourceOverride when set (the original,
 * unfiltered list), falling back to @c ctx.files otherwise. Entry points are
 * expected to set @c sourceOverride so each commit re-searches the original
 * list instead of narrowing the previous result.
 *
 * @param searchString The query to filter by (saved for state recovery).
 * @param ctx FilterCommitContext providing source lists and caller-owned commit state.
 * @param useNameOnly Search basenames.
 * @param useUnmountKey Search mount basenames without their final hash.
 * @return True if matches were found and the committed filter was updated; false
 *         if the query is empty or no matches exist. Also returns true,
 *         without replacing the committed filter, when the query matches every entry.
 */
bool applyFilterCore(const std::string& searchString, FilterCommitContext& ctx,
	bool useNameOnly, bool useUnmountKey) {

	if (searchString.empty()) return false;

	const std::vector<std::string>& sourceList =
		ctx.sourceOverride ? *ctx.sourceOverride : ctx.files;

	const auto tempIndices = collectFilterMatches(
		sourceList, searchString, useNameOnly, useUnmountKey);

	if (tempIndices.empty()) return false;

	if (tempIndices.size() == sourceList.size())
		return true; // Matches everything: nothing to filter.

	std::vector<std::string> tempFiltered;
	tempFiltered.reserve(tempIndices.size());
	for (std::size_t idx : tempIndices)
		tempFiltered.push_back(sourceList[idx]);

	commitFilteredResults(
		searchString,
		ctx,
		useNameOnly,
		std::move(tempFiltered),
		tempIndices);

	return true;

}
