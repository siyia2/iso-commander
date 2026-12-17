// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file filterSync.cpp
 * @brief Synchronization of filtered views with refreshed source lists.
 */

// Preserves filter results and source indices across database refreshes.

module isocmd.filter.backend.filterEngine;

import std;

import isocmd.filter.backend.filterQuery;

// ─── Committed filter sync ───────────────────────────────────────────────────

/**
 * @brief Preserve the first occurrence of each displayed path and test only
 * new entries. Source-order flags avoid sorting or duplicating matched indices.
 */
static std::vector<std::size_t> refreshedMatches(
	const std::vector<std::string>& files,
	const std::unordered_set<std::string>& oldPaths,
	const FilteringState& filter,
	const std::vector<std::string>& displayed)
{

	std::unordered_set<std::string_view> retained(displayed.begin(), displayed.end(), displayed.size());
	std::vector<bool> matched(files.size());
	std::vector<std::size_t> candidates;
	std::vector<std::string_view> texts;

	for (std::size_t i = 0; i < files.size(); ++i) {
		matched[i] = retained.erase(files[i]) != 0;
		if (!oldPaths.contains(files[i])) {
			candidates.push_back(i);
			texts.push_back(filterTargetView(files[i], filter.namesOnly));
		}
	}

	if (!texts.empty()) {
		for (auto hit : filterViewIndices(texts, filter.query))
			matched[candidates[hit]] = true;
	}

	std::vector<std::size_t> result;
	result.reserve(displayed.size());
	for (std::size_t i = 0; i < files.size(); ++i) {
		if (matched[i]) result.push_back(i);
	}
	return result;

}

/**
 * @brief Updates filtered results after the ISO database is reloaded.
 *
 * Keep existing displayed paths if they still exist, without testing them
 * again. Test only newly discovered paths using the query and filename-only
 * setting saved at commit time. Rebuild source indices for the new list;
 * clear the filter if no results remain.
 *
 * @param activeFilter Saved query and projection for the current filtered view.
 * @param newGlobal Complete list after database refresh.
 * @param oldPaths Paths present before the reload.
 * @param filteredFiles In/out: the displayed matches.
 * @param isFiltered In/out: cleared if no results remain.
 */
void refreshFilterKeepingResults(
	const std::vector<std::string>& newGlobal,
	const std::unordered_set<std::string>& oldPaths,
	std::optional<FilteringState>& activeFilter,
	std::vector<std::string>& filteredFiles,
	bool& isFiltered)
{

	if (!isFiltered || !activeFilter.has_value()) return;

	auto result = refreshedMatches(newGlobal, oldPaths, *activeFilter, filteredFiles);
	filteredFiles.clear();
	if (result.empty()) {
		activeFilter.reset();
		isFiltered = false;
		return;
	}

	filteredFiles.reserve(result.size());
	for (std::size_t idx : result) {
		filteredFiles.push_back(newGlobal[idx]);
	}

	activeFilter->originalIndices = std::move(result);

}

/**
 * @brief Refreshes source indices for the currently filtered ISO files.
 *
 * Maps each path in @p filteredFiles to its position in that list, then scans
 * @p globalIsoFileList once to find each path's current index there. The
 * resulting indices replace @c originalIndices of the committed filter,
 * in the same order as @p filteredFiles. No filter queries are reapplied.
 *
 * The filter is left unmodified if @p activeFilter or @p filteredFiles is
 * empty, or if any filtered path is not found in @p globalIsoFileList (which
 * includes an empty global list).
 *
 * Keeps source indices synchronized after the global ISO list is reordered,
 * such as when toggling filenames-only display mode, while preserving the
 * current filtered results.
 *
 * @note Paths are assumed to be unique in both @p filteredFiles and
 *       @p globalIsoFileList. Only the first occurrence of a path in the
 *       global list is used.
 *
 * @param globalIsoFileList Complete ISO list used to resolve the current paths.
 * @param activeFilter    The committed filter whose source indices are updated.
 * @param filteredFiles     The currently filtered ISO file paths. Must
 *                          outlive the call, since the lookup map holds
 *                          views into it.
 */
void refreshFilteredSourceIndices(
	const std::vector<std::string>& globalIsoFileList,
	std::optional<FilteringState>& activeFilter,
	const std::vector<std::string>& filteredFiles)
{

	if (!activeFilter.has_value() || filteredFiles.empty()) return;

	// Only the F filtered paths are stored; views avoid copying strings.
	std::unordered_map<std::string_view, std::size_t> wanted;
	wanted.reserve(filteredFiles.size());
	for (std::size_t k = 0; k < filteredFiles.size(); ++k)
		wanted.emplace(filteredFiles[k], k);

	std::vector<std::size_t> currentIndices(filteredFiles.size());
	std::size_t found = 0;

	for (std::size_t i = 0; i < globalIsoFileList.size() && found < wanted.size(); ++i) {
		const auto it = wanted.find(globalIsoFileList[i]);
		if (it != wanted.end()) {
			currentIndices[it->second] = i;
			++found;
		}
	}

	if (found != wanted.size()) return;   // incomplete mapping, leave filter alone

	activeFilter->originalIndices = std::move(currentIndices);

}
