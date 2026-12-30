// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file sync.cpp
 * @brief Synchronization of filtered views with refreshed source lists.
 */

/**
 * Preserves filter results and source indices across database refreshes.
 */

module isocmd.backend.filter.engine;

import std;

import isocmd.backend.filter.query;

/**
 * Committed filter sync
 */

/**
 * @brief Preserve the first occurrence of each displayed path and test only
 * new entries. Source-order flags avoid sorting or duplicating matched indices.
 */
static std::vector<std::size_t> refreshedMatches(
	const std::vector<std::string>& files,
	const std::vector<std::string>& previous,
	const FilteringState& filter,
	const std::vector<std::string>& displayed) {
	std::unordered_set<std::string_view> oldPaths(previous.begin(), previous.end(), previous.size());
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
		for (auto hit : filterViewIndices(texts, filter.query)) {
			matched[candidates[hit]] = true;
		}
	}

	std::vector<std::size_t> result;
	result.reserve(displayed.size());
	for (std::size_t i = 0; i < files.size(); ++i) {
		if (matched[i]) {
			result.push_back(i);
		}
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
 * @param previous Previous snapshot backing the temporary lookup keys.
 * @param filteredFiles In/out: the displayed matches.
 * @param isFiltered In/out: cleared if no results remain.
 */
void refreshFilterKeepingResults(
	const std::vector<std::string>& newGlobal,
	const std::vector<std::string>& previous,
	std::optional<FilteringState>& activeFilter,
	std::vector<std::string>& filteredFiles,
	bool& isFiltered) {
	if (!isFiltered || !activeFilter.has_value()) {
		return;
	}

	auto result = refreshedMatches(newGlobal, previous, *activeFilter, filteredFiles);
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
 * @brief Reorder committed matches to follow the newly sorted source list.
 * Preserve membership and query settings; leave the view unchanged if a path
 * is missing. Use the first source occurrence of each displayed path.
 */
void refreshFilteredSourceIndices(
	const std::vector<std::string>& globalIsoFileList,
	std::optional<FilteringState>& activeFilter,
	std::vector<std::string>& filteredFiles) {
	if (!activeFilter || filteredFiles.empty()) {
		return;
	}

	std::unordered_set<std::string_view> wanted(filteredFiles.begin(), filteredFiles.end());
	std::vector<std::size_t> indices;
	indices.reserve(wanted.size());
	for (std::size_t i = 0; i < globalIsoFileList.size() && !wanted.empty(); ++i) {
		if (wanted.erase(globalIsoFileList[i])) {
			indices.push_back(i);
		}
	}
	if (!wanted.empty()) {
		return;
	}

	std::vector<std::string> ordered;
	ordered.reserve(indices.size());
	for (auto i : indices) {
		ordered.push_back(globalIsoFileList[i]);
	}
	filteredFiles.swap(ordered);
	activeFilter->originalIndices = std::move(indices);
}
