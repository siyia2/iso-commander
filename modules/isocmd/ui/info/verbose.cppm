// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file verbose.cppm
 * @brief Verbose operation results, search summaries and refresh reports.
 */

export module isocmd.ui.info.verbose;

import std;
import isocmd.operations.mountRecords;
import isocmd.database.refreshReport;
import isocmd.ui.display.themes;

export {

	/**
	 * @brief Builds the display source path respecting the user's display preference.
	 *
	 * When displayConfig::toggleNamesOnly is false, returns "srcDir/srcFile";
	 * when true, returns only "srcFile". This avoids duplicating the conditional
	 * logic throughout the codebase.
	 *
	 * @param srcDir  Source directory path.
	 * @param srcFile Source filename.
	 * @return The formatted display string.
	 */
	std::string buildDisplaySrc(std::string_view srcDir, std::string_view srcFile);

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
	 * The shared instance is owned by VerboseResultStore.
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

	class VerboseResultStore {
		VerboseSets sets_;
		std::mutex mutex_;
		friend struct BatchReporter;

	public:
		// Read after worker completion, or on the UI thread for input errors.
		const VerboseSets& view() const { return sets_; }
		void clear();
		void clearInputErrors() { sets_.uniqueErrorTokenMessages.clear(); }
		void addInputError(std::string message) { sets_.uniqueErrorTokenMessages.insert(std::move(message)); }
		void addFailure(std::string message) {
			std::lock_guard lock(mutex_);
			sets_.operationFailed.insert(std::move(message));
		}
		template<class Record>
		void publish(std::vector<Record>& records) {
			std::lock_guard lock(mutex_);
			auto& target = [&]() -> auto& {
				if constexpr (std::is_same_v<Record, MountRecord>) return sets_.mountRecords;
				else return sets_.umountRecords;
			}();
			target.insert(target.end(), std::make_move_iterator(records.begin()),
				std::make_move_iterator(records.end()));
		}
	};

	extern VerboseResultStore verboseResults;

	/**
	 * @brief Buffer worker messages and publish all categories under a single lock.
	 * Call flush() before the worker returns. Tests can supply isolated result sets.
	 */
	struct BatchReporter {
		using Messages = std::unordered_set<std::string>;
	private:
		Messages& successes = verboseResults.sets_.operationCompleted;
		Messages& errors = verboseResults.sets_.operationFailed;
		std::mutex& mutex = verboseResults.mutex_;
		std::size_t limit = 50;
		Messages& skips = verboseResults.sets_.operationSkipped;

	public:
		BatchReporter() = default;
		std::size_t batchLimit() const { return limit; }
		BatchReporter(Messages& successSet, Messages& errorSet, std::mutex& resultMutex,
			std::size_t batchLimit = 50)
			: successes(successSet), errors(errorSet), mutex(resultMutex), limit(batchLimit) {}

		std::vector<std::string> completed{}, failed{}, skipped{};

		/** @brief Publish pending results, retaining local capacity. */
		void flush();

		/** @brief Buffer a transfer outcome and check only the category that grew. */
		void addSuccess(std::string message);

		/** @brief Buffer a failed transfer. */
		void addError(std::string message);
	};

	/**
	 * @brief Resets the global verbose tracking state.
	 *
	 * Clears all entries from the shared result store, including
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
	 * @brief Selects the result groups and their display order for verbose output.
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
	 * `verboseImageSearchResults` reads these and clears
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
	 * Prints the total number of files processed, the saved search
	 * diagnostics (invalid paths and traversal errors), the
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
	 * Diagnostics are formatted once before the wait and retained for repaint.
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
