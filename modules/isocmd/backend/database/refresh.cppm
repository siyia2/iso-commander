// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file refresh.cppm
 * @brief Results exchanged between background imports and the interactive UI.
 */

export module isocmd.backend.database.refresh;

import std;

export {
	/** @brief Return scan totals, persistence status and diagnostics to the report renderer. */
	struct DatabaseRefreshReport {
		std::size_t totalProcessed = 0;
		std::size_t deltaCount = 0;
		double totalElapsed = 0.0;

		bool hasValidPaths = false;
		bool hasIsoFiles = false;
		bool newISOFound = false;
		bool saveSuccess = false;
		bool saveFailed = false;
		bool cancelled = false;

		std::unordered_set<std::string> invalidPaths;
		std::unordered_set<std::string> uniqueErrorMessages;
	};

	/**
	 * @brief Inputs to a completed ISO database refresh.
	 *
	 * Bundles the scan outputs that `finalizeDatabaseRefresh` needs to
	 * persist, reconcile, and report. `newISOFound` records whether the merge added paths.
	 */
	struct DatabaseRefreshResult {
		/**
		 * @brief Discovered ISO paths to be saved.
		 */
		std::vector<std::string>& allIsoFiles;

		/**
		 * @brief Base directories successfully traversed.
		 */
		std::vector<std::string>& validPaths;

		/**
		 * @brief Directories skipped due to permissions or existence errors.
		 */
		std::unordered_set<std::string>& invalidPaths;

		/**
		 * @brief Deduplicated system-level I/O errors.
		 */
		std::unordered_set<std::string>& uniqueErrorMessages;

		/**
		 * @brief Atomic count of files scanned.
		 */
		std::atomic<std::size_t>& totalFiles;

		/**
		 * @brief On entry, whether the scan produced delta changes; may be mutated by the save step.
		 */
		bool& newISOFound;

		/**
		 * @brief Refresh origin (see monotonicNowNs()); used for elapsed time.
		 */
		std::int64_t start_time_ns;
	};

	/**
	 * @brief Reconciles and persists a scan result, then prepares its presentation data.
	 */
	DatabaseRefreshReport finalizeDatabaseRefresh(DatabaseRefreshResult& result);
}
