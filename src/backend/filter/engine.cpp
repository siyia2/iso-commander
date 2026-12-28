// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file engine.cpp
 * @brief Filtering of list entries and management of matching indices.
 */

module isocmd.backend.filter.engine;

import std;

import isocmd.backend.filter.query;

std::optional<FilteringState> activeFilter;

/**
 * @brief Collects matching source indices without copying candidate strings.
 */
static std::vector<std::size_t> collectFilterMatches(
	const std::vector<std::string>& sourceList,
	const std::string& searchString,
	bool useNameOnly,
	bool useUnmountKey,
	const FilterProjection* projection) {
	if (projection && &projection->source == &sourceList && projection->namesOnly == useNameOnly &&
		projection->unmountKey == useUnmountKey && projection->lower.size() == sourceList.size()) {
		if (!useNameOnly && !useUnmountKey) {
			return filterFilesIndices(sourceList, searchString, &projection->lower);
		}
		if (projection->labels.size() == sourceList.size()) {
			return filterViewIndices(projection->labels, searchString, &projection->lower);
		}
	}

	if (!useNameOnly && !useUnmountKey) {
		return filterFilesIndices(sourceList, searchString);
	}

	std::vector<std::string_view> derived;
	derived.reserve(sourceList.size());
	for (const auto& path : sourceList) {
		derived.push_back(filterTargetView(path, useNameOnly, useUnmountKey));
	}

	return filterViewIndices(derived, searchString);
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
 * @param projection Optional prepared keys. Always evaluate the submitted query against the full source.
 * @return True if matches were found and the committed filter was updated; false
 *         if the query is empty or no matches exist. Also returns true,
 *         without replacing the committed filter, when the query matches every entry.
 */
bool applyFilterCore(const std::string& searchString, FilterCommitContext& ctx,
	bool useNameOnly, bool useUnmountKey, const FilterProjection* projection) {
	if (searchString.empty()) {
		return false;
	}

	const std::vector<std::string>& sourceList =
		ctx.sourceOverride ? *ctx.sourceOverride : ctx.files;

	auto tempIndices = collectFilterMatches(
		sourceList, searchString, useNameOnly, useUnmountKey, projection);

	if (tempIndices.empty()) {
		return false;
	}

	if (tempIndices.size() == sourceList.size()) {
		return true; // Matches everything: nothing to filter.
	}

	std::vector<std::string> tempFiltered;
	tempFiltered.reserve(tempIndices.size());
	for (std::size_t idx : tempIndices) {
		tempFiltered.push_back(sourceList[idx]);
	}

	// Build the subset before replacing ctx.files, which can also be the source.
	ctx.files = std::move(tempFiltered);
	ctx.currentPage = 0;
	ctx.needsScreenClear = true;
	activeFilter = FilteringState{std::move(tempIndices), searchString, useNameOnly};
	ctx.isFiltered = true;
	return true;
}
