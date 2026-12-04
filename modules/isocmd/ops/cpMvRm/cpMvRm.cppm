// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.ops.cpMvRm.cpMvRm;

import std;
import isocmd.platform.posix;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

namespace fs = std::filesystem;

enum class FileOperation { Copy, Move, Remove };

/// Input options for an ISO file operation batch.
struct FileOperationOptions {
	const std::vector<std::string>& isoFiles; ///< Source ISO file paths to operate on.
	std::string destinationInput;                  ///< Raw destination directory string from user input.
	FileOperation operation;
	bool overwriteExisting = false;           ///< True to overwrite existing destination files.
};

/// Shared progress counters and recorded destination paths for an ISO operation.
struct FileOperationProgress {
	std::atomic<std::size_t>& completedBytes;          ///< Total bytes processed across operations.
	std::atomic<std::size_t>& completedTasks;          ///< Count of completed tasks.
	std::atomic<std::size_t>& failedTasks;             ///< Count of failed tasks.
	std::vector<std::string>& importableDestPaths;  ///< Successful destinations and existing regular-file conflicts.
	std::mutex& destPathsMutex;                   ///< Mutex guarding @c importableDestPaths.
	std::atomic<std::size_t>* cancelledTasks = nullptr; ///< Subset of failed tasks that were cancelled.
};

/**
- Orchestrates high-level ISO file operations (Copy, Move, or Delete).
- Tracks progress via atomic counters and ensures thread-safe path recording.
 */
void executeFileOperationChunk(const FileOperationOptions& options,
                            const std::vector<int>& chunk,
                            FileOperationProgress& progress);


/**
 * @enum TransferOp
 * @brief Kind of file transfer performed by the copy/move pipeline.
 *
 * Replaces the pair of @c isMove / @c isCopy booleans in the internal transfer
 * structs, so the invalid "both true" / "both false" states cannot be built.
 */
enum class TransferOp { Copy, Move };

/**
 * @struct TransferPaths
 * @brief Source/destination paths plus the display strings used in messages.
 *
 * Shared by the destination check, the move operation, and the buffered copy
 * operation so the same six fields are not redeclared in each of them.
 */
struct TransferPaths {
	const fs::path& srcPath;                          ///< Full source filesystem path
	const fs::path& destPath;                         ///< Full destination filesystem path
	std::string_view srcDir;                          ///< Source directory for display/logging
	std::string_view srcFile;                         ///< Source filename for display/logging
	std::string_view destDirProcessed;                ///< Processed destination directory for display/logging
	std::string_view destFile;                        ///< Destination filename for display/logging
};

/**
 * @struct MultiDestState
 * @brief Per-source-file tracking state for multi-destination copy/move.
 *
 * Updated while the destinations of one source file are processed and read
 * afterwards to decide whether the source may be removed after a move.
 */
struct MultiDestState {
	int validDestinations = 0;                      ///< Incremented for each non-same-file destination
	bool atLeastOneCopySucceeded = false;             ///< Set when at least one multi-dest move copy succeeds
	bool sourceRenamed = false;                       ///< Final destination already consumed the source
};

/**
 * @struct DestinationCheckParams
 * @brief Inputs for validating and dispatching one copy/move destination.
 */
struct DestinationCheckParams {
	TransferPaths paths;                              ///< Source/destination paths and display strings
	TransferOp op = TransferOp::Copy;                 ///< Copy or move
	bool overwriteExisting = false;                   ///< True if existing destinations may be overwritten
	std::size_t fileSize = 0;                              ///< Source file size in bytes
	std::size_t destDirCount = 0;                          ///< Number of destination directories targeted
	bool tryFinalRename = false;                      ///< This destination is processed last and may consume the source
	MultiDestState& state;                            ///< Mutable tracking state shared across a file's destinations
	std::vector<std::string>* importableDestPaths = nullptr; ///< Optional: collects successful destinations and existing regular-file conflicts
	std::mutex* destPathsMutex = nullptr;             ///< Optional: protects @c importableDestPaths
};

// ======================================================================
// Helper classes & functions
// ======================================================================

/**
 * @brief Thread-local batched reporter for success/error messages.
 *
 * Each worker thread creates its own instance. Messages are first buffered
 * locally; when the buffer reaches a threshold they are flushed under the
 * global mutex to the shared verboseSets containers. This reduces mutex
 * contention compared to locking on every message.
 *
 * @note Must call flush() when the thread finishes to ensure no messages
 *       are left in the local buffers.
 */
class BatchReporter {
public:
	/**
	 * @brief Constructs a batched reporter tied to global sets.
	 * @param globalIsos   Reference to the global completed operations set.
	 * @param globalErrors Reference to the global failed operations set.
	 * @param mutex        Mutex protecting both global sets.
	 * @param batchSize    Number of messages to accumulate before auto-flushing.
	 */
	BatchReporter(std::unordered_set<std::string>& globalIsos,
	              std::unordered_set<std::string>& globalErrors,
	              std::mutex& mutex,
	              std::size_t batchSize = 50);

	/**
	 * @brief Buffers a success message and flushes if the batch size is reached.
	 * @param msg The formatted success message to add.
	 */
	void addSuccess(std::string msg);

	/**
	 * @brief Buffers an error message and flushes if the batch size is reached.
	 * @param msg The formatted error message to add.
	 */
	void addError(std::string msg);

	/**
	 * @brief Immediately flushes all buffered messages to the global sets.
	 * @details Must be called when the worker thread finishes processing
	 *          to ensure no messages remain in local buffers.
	 */
	void flush();

private:
	/**
	 * @brief Checks if either local buffer has reached the batch threshold
	 *        and flushes if so.
	 */
	void tryFlush();

	std::vector<std::string> localIsos_;            ///< Thread-local success buffer
	std::vector<std::string> localErrors_;          ///< Thread-local error buffer
	std::unordered_set<std::string>& globalIsos_;   ///< Global completed set
	std::unordered_set<std::string>& globalErrors_; ///< Global failed set
	std::mutex& mutex_;                             ///< Protects global sets
	const std::size_t batchSize_;                        ///< Flush threshold
};

/**
 * @brief Bundles all shared state that flows through every file operation.
 *
 * Groups counters, batch reporting, the operation success flag, and an optional
 * ownership-change callback into a single object. This eliminates the need to
 * pass 8-12 separate parameters to every operation function.
 *
 * Thread-local; one instance per worker thread.
 */
struct OperationContext {
	BatchReporter& reporter;                               ///< Batched message output
	std::atomic<std::size_t>* completedTasks = nullptr;         ///< Successful operation counter
	std::atomic<std::size_t>* failedTasks    = nullptr;         ///< Failed operation counter
	std::atomic<bool>&   operationSuccessful;              ///< Set to false on any failure
	/// Optional callback to chown newly created files to the real user.
	std::function<void(const std::filesystem::path&)> changeOwnership;
	/// Bytes processed counter (copy/move/delete progress). Optional.
	std::atomic<std::size_t>* completedBytes = nullptr;
	std::atomic<std::size_t>* cancelledTasks = nullptr;
};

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

/// Resolves the real (invoking) user and group IDs and names.
void getRealUserId(
    posix::uid_t& real_uid,
    posix::gid_t& real_gid,
    std::string& real_username,
    std::string& real_groupname
);

/// Copies a file to a temporary destination and renames it on success.
bool bufferedCopyWithProgress(
    const fs::path& src,
    const fs::path& dst,
    std::atomic<std::size_t>* completedBytes,
    std::error_code& ec
);

/// Logs the result of a copy or move and updates operation counters.
void logOperationResult(
    OperationContext& ctx,
    bool success,
    bool cancelled,
    const std::error_code& ec,
    std::string_view srcDir,
    std::string_view srcFile,
    std::string_view destDirProcessed,
    std::string_view destFile
);

/// Performs a buffered copy to one destination and reports its result.
bool performBufferedCopyOperation(
    OperationContext& ctx,
    const TransferPaths& paths
);

/// Performs a move to one destination, using copy/delete across devices.
bool performMoveOperation(
    OperationContext& ctx,
    const TransferPaths& paths,
    std::size_t fileSize
);

/// Handles the interactive confirmation for permanently deleting files.
bool handleDeleteOperation(
    const std::vector<std::string>& isoFiles,
    const std::vector<std::vector<int>>& indexChunks,
    bool& resetFilterAfterOperation,
    bool& deleteAborted
);

/// Performs a single-file deletion and reports its result.
void performDeleteOperation(
    OperationContext& ctx,
    const fs::path& srcPath,
    std::string_view srcDir,
    std::string_view srcFile,
    std::size_t fileSize
);

} // extern "C++"
