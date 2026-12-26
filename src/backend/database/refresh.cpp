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
 * @brief Reconcile scan results with the database and prepare the refresh report.
 */
DatabaseRefreshReport finalizeDatabaseRefresh(DatabaseRefreshResult& result) {
	if (result.newISOFound) {
		loadFromDatabase(isoListStore.mutableView());
	}
	const bool cancelled = GlobalState::g_operationCancelled.load();
	const auto saved = cancelled ? DatabaseSaveResult{DatabaseSaveStatus::Unchanged}
		: saveToDatabase(result.allIsoFiles);
	result.newISOFound = saved.added != 0;
	const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
	const double totalElapsed = static_cast<double>(now - result.start_time_ns) / 1e9;
	return {
		.totalProcessed = result.totalFiles.load(),
		.deltaCount = saved.added,
		.totalElapsed = totalElapsed,
		.hasValidPaths = !result.validPaths.empty(),
		.hasIsoFiles = !result.allIsoFiles.empty(),
		.newISOFound = result.newISOFound,
		.saveSuccess = saved.status == DatabaseSaveStatus::Updated,
		.saveFailed = saved.status == DatabaseSaveStatus::Failed,
		.cancelled = cancelled,
		.invalidPaths = result.invalidPaths,
		.uniqueErrorMessages = result.uniqueErrorMessages,
	};
}
