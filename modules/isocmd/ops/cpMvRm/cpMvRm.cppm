// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cpMvRm.cppm
 * @brief File transfer state and copy, move and removal entry points.
 */

export module isocmd.ops.cpMvRm.cpMvRm;

import std;
import isocmd.platform.posix;

export {

	namespace fs = std::filesystem;

	enum class FileOperation { Copy, Move, Remove };

	/**
	 * @brief Input options for an ISO file operation batch.
	 */
	struct FileOperationOptions {
		/**
		 * @brief Source ISO file paths to operate on.
		 */
		const std::vector<std::string>& isoFiles;

		/**
		 * @brief Raw destination directory string from user input.
		 */
		std::string destinationInput;
		FileOperation operation;

		/**
		 * @brief True to overwrite existing destination files.
		 */
		bool overwriteExisting = false;
	};

	/** @brief Share one recovery scan per destination across a batch's workers. */
	struct CopyRecovery {
		std::mutex mutex;
		std::set<std::pair<posix::dev_t, posix::ino_t>> directories;
	};

	/**
	 * @brief Shared progress counters and recorded destination paths for an ISO operation.
	 */
	struct FileOperationProgress {
		/**
		 * @brief Total bytes processed across operations.
		 */
		std::atomic<std::size_t>& completedBytes;

		/**
		 * @brief Count of completed tasks.
		 */
		std::atomic<std::size_t>& completedTasks;

		/**
		 * @brief Count of failed tasks.
		 */
		std::atomic<std::size_t>& failedTasks;

		/**
		 * @brief Successful destinations and existing regular-file conflicts.
		 */
		std::vector<std::string>& importableDestPaths;

		/**
		 * @brief Mutex guarding @c importableDestPaths.
		 */
		std::mutex& destPathsMutex;

		/**
		 * @brief Subset of failed tasks that were cancelled.
		 */
		std::atomic<std::size_t>* cancelledTasks = nullptr;
		CopyRecovery recovery{};
	};

	/**
	 * @brief Orchestrates high-level ISO file operations (Copy, Move, or Delete).
	 * - Tracks progress via atomic counters and ensures thread-safe path recording.
	 */
	void executeFileOperationChunk(const FileOperationOptions& options,
		const std::vector<int>& chunk,
		FileOperationProgress& progress);


	/**
	 * @brief Source/destination paths plus the display strings used in messages.
	 *
	 * @struct TransferPaths
	 *
	 * Shared by the destination check, the move operation, and the buffered copy
	 * operation so the same six fields are not redeclared in each of them.
	 */
	struct TransferPaths {
		/**
		 * @brief Full source filesystem path
		 */
		const fs::path& srcPath;

		/**
		 * @brief Full destination filesystem path
		 */
		const fs::path& destPath;

		/**
		 * @brief Source directory for display/logging
		 */
		std::string_view srcDir;

		/**
		 * @brief Source filename for display/logging
		 */
		std::string_view srcFile;

		/**
		 * @brief Processed destination directory for display/logging
		 */
		std::string_view destDirProcessed;

		/**
		 * @brief Destination filename for display/logging
		 */
		std::string_view destFile;
	};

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
		 *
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
		 *
		 * @param msg The formatted success message to add.
		 */
		void addSuccess(std::string msg);

		/**
		 * @brief Buffers an error message and flushes if the batch size is reached.
		 *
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

		/**
		 * @brief Thread-local success buffer
		 */
		std::vector<std::string> localIsos_;

		/**
		 * @brief Thread-local error buffer
		 */
		std::vector<std::string> localErrors_;

		/**
		 * @brief Global completed set
		 */
		std::unordered_set<std::string>& globalIsos_;

		/**
		 * @brief Global failed set
		 */
		std::unordered_set<std::string>& globalErrors_;

		/**
		 * @brief Protects global sets
		 */
		std::mutex& mutex_;

		/**
		 * @brief Flush threshold
		 */
		const std::size_t batchSize_;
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
		/**
		 * @brief Batched message output
		 */
		BatchReporter& reporter;

		/**
		 * @brief Successful operation counter
		 */
		std::atomic<std::size_t>* completedTasks = nullptr;

		/**
		 * @brief Failed operation counter
		 */
		std::atomic<std::size_t>* failedTasks    = nullptr;

		/**
		 * @brief Set to false on any failure
		 */
		std::atomic<bool>&   operationSuccessful;

		/**
		 * @brief Optional callback to chown newly created files to the real user.
		 */
		std::function<void(const std::filesystem::path&)> changeOwnership;

		/**
		 * @brief Bytes processed counter (copy/move/delete progress). Optional.
		 */
		std::atomic<std::size_t>* completedBytes = nullptr;
		std::atomic<std::size_t>* cancelledTasks = nullptr;
		CopyRecovery* recovery = nullptr;

		/**
		 * @brief Account for one failed task, including observed cancellation.
		 */
		void fail(std::string message, bool cancelled = false);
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

	/**
	 * @brief Resolves the invoking user's numeric ownership IDs.
	 */
	std::pair<posix::uid_t, posix::gid_t> invokingOwner();

	/**
	 * @brief Copies a file to a temporary destination and renames it on success.
	 */
	bool bufferedCopyWithProgress(
		const fs::path& src,
		const fs::path& dst,
		std::atomic<std::size_t>* completedBytes,
		std::error_code& ec,
		CopyRecovery* recovery = nullptr
	);

	/**
	 * @brief Logs the result of a copy or move and updates operation counters.
	 */
	bool logOperationResult(OperationContext& ctx, const TransferPaths& paths,
	                        bool success, const std::error_code& ec);

	/**
	 * @brief Attempt a rename and account for the full file on success.
	 */
	bool renameTransfer(OperationContext& ctx, const TransferPaths& paths, std::size_t fileSize);

	/**
	 * @brief Performs a buffered copy to one destination and reports its result.
	 */
	bool performBufferedCopyOperation(
		OperationContext& ctx,
		const TransferPaths& paths
	);

	/**
	 * @brief Performs a move to one destination, using copy/delete across devices.
	 */
	bool performMoveOperation(
		OperationContext& ctx,
		const TransferPaths& paths,
		std::size_t fileSize
	);

	/**
	 * @brief Performs a single-file deletion and reports its result.
	 */
	void performDeleteOperation(
		OperationContext& ctx,
		const fs::path& srcPath,
		std::string_view srcDir,
		std::string_view srcFile,
		std::size_t fileSize
	);

}
