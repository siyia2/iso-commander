// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file refresh.cpp
 * @brief Assembly of background refresh results for the UI.
 */

module isocmd.backend.database.refresh;

import std;
import isocmd.backend.database.storage;
import isocmd.backend.database.isoList;
import isocmd.backend.infra.cancellation;

/**
 * @brief Counts entries in @p allIsoFiles that are not in
 * @p globalIsoFileList.
 *
 * @param allIsoFiles      Newly discovered ISO file list to test against the cache.
 * @param globalIsoFileList Current cached ISO file list (previous database state).
 * @return Number of new entries in @p allIsoFiles not present in
 *         @p globalIsoFileList.
 */
static int countDifferentEntries(const std::vector<std::string>& allIsoFiles, const std::vector<std::string>& globalIsoFileList) {
	std::unordered_set<std::string_view> globalSet;
	globalSet.reserve(globalIsoFileList.size());

	for (const auto& file : globalIsoFileList) {
		globalSet.insert(file);
	}

	int count = 0;
	for (const auto& file : allIsoFiles) {
		if (globalSet.find(file) == globalSet.end()) {
			count++;
		}
	}

	return count;
}

/**
 * @brief Reconcile scan results with the database and prepare the refresh report.
 */
DatabaseRefreshReport finalizeDatabaseRefresh(DatabaseRefreshResult& result) {
	if (result.newISOFound) {
		loadFromDatabase(isoListStore.mutableView());
	}
	const bool saveSuccess = GlobalState::g_operationCancelled
		? false : saveToDatabase(result.allIsoFiles, &result.newISOFound);
	const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
	const double totalElapsed = static_cast<double>(now - result.start_time_ns) / 1e9;
	const int deltaCount = (!result.allIsoFiles.empty() && saveSuccess && result.newISOFound)
		? countDifferentEntries(result.allIsoFiles, isoListStore.view()) : 0;
	return {
		.totalProcessed = result.totalFiles.load(),
		.deltaCount = deltaCount,
		.totalElapsed = totalElapsed,
		.hasValidPaths = !result.validPaths.empty(),
		.hasIsoFiles = !result.allIsoFiles.empty(),
		.newISOFound = result.newISOFound,
		.saveSuccess = saveSuccess,
		.cancelled = GlobalState::g_operationCancelled,
		.invalidPaths = result.invalidPaths,
		.uniqueErrorMessages = result.uniqueErrorMessages,
	};
}
