// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file verbose.cppm
 * @brief Verbose operation results, search summaries and refresh reports.
 */

export module isocmd.ui.info.verbose;

import std;
import isocmd.ops.mountRecords;
import isocmd.database.refreshReport;
import isocmd.ui.display.themes;

export {

	/**
	 * @brief Monotonic timestamp in nanoseconds, for the @c start_time_ns fields below.
	 * Keeps the chrono header out of this header, which many translation units include.
	 */
	std::int64_t monotonicNowNs();

	/**
	 * @brief Holds verbose output sets for operation results and user input.
	 *
	 * @details Aggregates messages produced during batch operations into four
	 * categorised sets, which are consumed by verbosePrint() at the end of
	 * each operation.
	 *
	 *   - operationCompleted        Success messages.
	 *   - operationFailed           Failure messages.
	 *   - operationSkipped          Skip messages.
	 *   - uniqueErrorTokenMessages  Deduplicated user-input validation error tokens.
	 *
	 * The single instance is defined in verbose.cpp.
	 * All concurrent writes must be protected by GlobalMutexes::resultSetsMutex.
	 */
	struct VerboseSets {
		std::unordered_set<std::string> operationCompleted;
		std::unordered_set<std::string> operationFailed;
		std::unordered_set<std::string> operationSkipped;
		std::unordered_set<std::string> uniqueErrorTokenMessages;

		/**
		 * @brief Mount results; formatted at print time.
		 */
		std::vector<MountRecord>        mountRecords;

		/**
		 * @brief Unmount results; formatted at print time.
		 */
		std::vector<UmountRecord>       umountRecords;
	};

	extern VerboseSets verboseSets;

	/**
	 * @brief Resets the global verbose tracking state.
	 *
	 * Clears all entries from the global verboseSets instance, including
	 * completed, failed, and skipped operations, plus unique error messages.
	 */
	void clearGlobalVerboseSets();

	// --- Output & Logging Functions ---

	/**
	 * @brief Inserts the fixed IDX operation label and themed colon after a result status.
	 * Adds a failure status to input-validation messages that have none.
	 */
	std::string formatVerboseLine(std::string_view operation, std::string_view line);

	/**
	 * @brief Prints categorized results with a status symbol and inline operation label on each entry.
	 */
	enum class VerboseLayout {
		Basic,
		Mount,
		Conversion
	};

	/**
	 * @brief Display sorted operation results in the selected layout and repaint on resize.
	 */
	void verbosePrint(std::string_view operation, VerboseLayout layout);

	/**
	 * @brief Outputs a list of unique error messages collected during execution.
	 */
	void displayErrors();

	// --- Search & Discovery ---

	/**
	 * @brief Inputs to a completed image-file search.
	 *
	 * Groups the values describing *what was searched* and *what was found*.
	 * `verboseImageSearchResults` reads these and (via `verboseFind`) clears
	 * the two error/path sets on completion, so the struct is passed by
	 * non-const reference.
	 *
	 * @warning The two `std::unordered_set` members are cleared by
	 *          `verboseImageSearchResults`. Treat the struct as
	 *          "consumed" after the call.
	 */
	struct ImageSearchReportContext {
		/**
		 * @brief Target format label (e.g. ".bin/.img").
		 */
		std::string fileExtension;

		/**
		 * @brief Files discovered this run.
		 */
		std::unordered_set<std::string>& discoveredImagePaths;

		/**
		 * @brief Invalid paths; cleared by the call.
		 */
		std::unordered_set<std::string>& invalidDirectoryPaths;

		/**
		 * @brief Deduplicated traversal errors; cleared by the call.
		 */
		std::unordered_set<std::string>& searchErrors;

		/**
		 * @brief Base directories traversed.
		 */
		const std::vector<std::string>& directoryPaths;

		/**
		 * @brief Current working cache.
		 */
		const std::vector<std::string>& files;

		/**
		 * @brief Whether the scan produced new files.
		 */
		bool newFilesFound;

		/**
		 * @brief Suppresses the "no new files" / "cache empty" branches.
		 */
		bool list;

		/**
		 * @brief Cache count before this search.
		 */
		int previousCacheSize;

		/**
		 * @brief Aggregate regular-file count from discoverAndCacheImageFiles().
		 */
		const std::atomic<std::size_t>& totalFiles;

		/**
		 * @brief Search start (see monotonicNowNs()); used for elapsed time.
		 */
		std::int64_t start_time_ns;
	};

	/**
	 * @brief Summarizes the results of an image file search operation.
	 *
	 * Prints the total number of files processed, the captured `verboseFind()`
	 * output (invalid paths, traversal errors, interruption message), the
	 * found/cached summary, and the elapsed time.
	 *
	 * The whole block is produced by an internal render lambda that clears
	 * the screen and prints it. `pressEnterToContinueWithRepaint()` invokes
	 * the lambda once at entry and again after clearing the screen on every
	 * SIGWINCH, so a resize during the wait redraws the block from a known
	 * top. No `ListResizeWatcher` is installed; the prompt owns resize handling.
	 *
	 * If `repaintCallerHeader` is non-empty, the render lambda calls it before
	 * printing the block. Use it to reprint the caller's prompt line so it
	 * survives a resize.
	 *
	 * `verboseFind()` mutates its set arguments (clears them), so it runs once,
	 * before the wait, with its `std::cout`/`std::cerr` writes redirected into
	 * an `ostringstream`; the captured text is replayed by the render lambda.
	 *
	 * @param req                 Search inputs and in/out sets (see struct docs).
	 * @param repaintCallerHeader Optional callback that reprints the caller's
	 *                            screen header on a resize during the wait.
	 *                            When empty, the block starts from a cleared
	 *                            screen with no caller context.
	 *
	 * @warning `req.invalidDirectoryPaths` and `req.searchErrors` are
	 *          cleared unconditionally before this function returns.
	 */
	void verboseImageSearchResults(
		ImageSearchReportContext& req,
		const std::function<void()>& repaintCallerHeader = {}
	);

	// --- Database ---

	/**
	 * @brief Displays a prepared refresh report and waits for Enter with resize repaint.
	 */
	void displayDatabaseRefreshReport(const DatabaseRefreshReport& report,
		const VerboseAndDatabaseTheme& theme,
		const std::function<void()>& repaintCallerHeader = {});

	/**
	 * @brief Displays the results of a selection session.
	 */
	void handleSelectIsoFilesResults(
		const std::string &operation,
		bool &verbose,
		bool &isFiltered,
		bool &resetFilterAfterOperation
	);

}
