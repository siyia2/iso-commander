// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.ui.info.verbose;

import std;
import isocmd.database.refreshReport;
import isocmd.ui.display.themes;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

/// Monotonic timestamp in nanoseconds, for the @c start_time_ns fields below.
/// Keeps <chrono> out of this header, which many translation units include.
std::int64_t monotonicNowNs();

/// Outcome category of one mount result.
enum class MountRecKind : std::uint8_t { Completed, Skipped, Failed };

/**
 * @brief Compact result of one mount attempt.
 *
 * Mount results used to be stored as fully formatted, colour-coded lines (about
 * 300 bytes each). A record keeps only what is needed to rebuild the line:
 * the image path and a code. The mount point is derived from the path, so it is
 * not stored. The line is formatted only when it is printed
 * (see forEachMountLine()).
 *
 * @c code is a pointer to a string with static storage duration: the failure
 * reason for Failed records, the filesystem type for Completed records
 * (interned), and unused for Skipped records.
 */
struct MountRecord {
	std::string  isoPath;
	const char*  code = nullptr;
	MountRecKind kind = MountRecKind::Completed;
};

/**
 * @brief Compact result of one unmount attempt (same idea as MountRecord).
 *
 * @c messageKey is one of the string literals "success", "error", "cancel",
 * "root_error"; the line is built from it and @c mountPoint when printed.
 */
struct UmountRecord {
	std::string mountPoint;
	const char* messageKey = nullptr;
	bool        completed  = false;
};

/// Number of stored unmount records (completed or failed).
std::size_t countUmountRecords(bool completed);

/// Like forEachMountLine(), for unmount results. Defined in umount.cpp.
void forEachUmountLine(bool completed, const std::function<void(std::string_view)>& fn);

/// Number of stored mount records of the given kind.
std::size_t countMountRecords(MountRecKind kind);

/**
 * @brief Calls @p fn once per distinct mount result of @p kind, as a formatted line.
 *
 * Lines are produced in the same order verbosePrint() uses for string sets
 * (case-insensitive, by displayed path), duplicates are dropped, and only one
 * line exists in memory at a time. Defined in mount.cpp.
 */
void forEachMountLine(MountRecKind kind, const std::function<void(std::string_view)>& fn);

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
	std::vector<MountRecord>        mountRecords; ///< Mount results; formatted at print time.
	std::vector<UmountRecord>       umountRecords; ///< Unmount results; formatted at print time.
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

/// Inserts the fixed IDX operation label and themed colon after a result status.
/// Adds a failure status to input-validation messages that have none.
std::string formatVerboseLine(std::string_view operation, std::string_view line);

/**
 * Prints categorized results with a status symbol and inline operation label on each entry.
 */
enum class VerboseLayout { Umount, Basic, Mount, Conversion };

void verbosePrint(std::unordered_set<std::string>& primarySet, std::unordered_set<std::string>& secondarySet,
std::unordered_set<std::string>& tertiarySet, std::unordered_set<std::string>& errorSet, VerboseLayout layout, std::string_view operation);

/**
 * Outputs a list of unique error messages collected during execution.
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
	std::string fileExtension;                                    ///< Target format label (e.g. ".bin/.img").
	std::unordered_set<std::string>& discoveredImagePaths;                   ///< Files discovered this run.
	std::unordered_set<std::string>& invalidDirectoryPaths;       ///< Invalid paths; cleared by the call.
	std::unordered_set<std::string>& searchErrors;         ///< Deduplicated traversal errors; cleared by the call.
	const std::vector<std::string>& directoryPaths;               ///< Base directories traversed.
	const std::vector<std::string>& files;                        ///< Current working cache.
	bool newFilesFound;                                           ///< Whether the scan produced new files.
	bool list;                                                    ///< Suppresses the "no new files" / "cache empty" branches.
	int previousCacheSize;                                          ///< Cache count before this search.
	const std::atomic<std::size_t>& totalFiles;                        ///< Aggregate regular-file count from discoverAndCacheImageFiles().
	std::int64_t start_time_ns;                                   ///< Search start (see monotonicNowNs()); used for elapsed time.
};

/**
 * Summarizes the results of an image file search operation.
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

/// Displays a prepared refresh report and waits for Enter with resize repaint.
void displayDatabaseRefreshReport(const DatabaseRefreshReport& report,
                                  const VerboseAndDatabaseTheme& theme,
                                  const std::function<void()>& repaintCallerHeader = {});

/// Displays the results of a selection session.
void handleSelectIsoFilesResults(
    const std::string &operation,
    bool &verbose,
    bool &isFiltered,
    bool &resetFilterAfterOperation
);

} // extern "C++"
