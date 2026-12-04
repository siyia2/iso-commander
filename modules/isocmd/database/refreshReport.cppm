// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.database.refreshReport;

import std;

export extern "C++" {

struct DatabaseRefreshReport {
	std::size_t totalProcessed = 0;
	int deltaCount = 0;
	double totalElapsed = 0.0;

	bool hasValidPaths = false;
	bool hasIsoFiles = false;
	bool newISOFound = false;
	bool saveSuccess = false;
	bool cancelled = false;

	std::unordered_set<std::string> invalidPaths;
	std::unordered_set<std::string> uniqueErrorMessages;
};

/**
 * @brief Inputs to a completed ISO database refresh.
 *
 * Bundles the scan outputs that `finalizeDatabaseRefresh` needs to
 * persist, reconcile, and report. `newISOFound` is passed by pointer to
 * `saveToDatabase()` and may be mutated.
 */
struct DatabaseRefreshResult {
	std::vector<std::string>& allIsoFiles;                     ///< Discovered ISO paths to be saved.
	std::vector<std::string>& validPaths;                      ///< Base directories successfully traversed.
	std::unordered_set<std::string>& invalidPaths;             ///< Directories skipped due to permissions or existence errors.
	std::unordered_set<std::string>& uniqueErrorMessages;      ///< Deduplicated system-level I/O errors.
	std::atomic<std::size_t>& totalFiles;                           ///< Atomic count of files scanned.
	bool& newISOFound;                                         ///< On entry, whether the scan produced delta changes; may be mutated by the save step.
	std::int64_t start_time_ns;                                ///< Refresh origin (see monotonicNowNs()); used for elapsed time.
};

/// Reconciles and persists a scan result, then prepares its presentation data.
DatabaseRefreshReport finalizeDatabaseRefresh(DatabaseRefreshResult& result);

} // extern "C++"
