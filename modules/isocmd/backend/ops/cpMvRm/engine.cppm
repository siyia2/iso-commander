// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file engine.cppm
 * @brief File transfer state and copy, move and removal entry points.
 */

export module isocmd.backend.ops.cpMvRm.engine;

import std;
import isocmd.backend.ops.shared.diagnostics;
import isocmd.backend.platform.posix;

export {
	namespace fs = std::filesystem;

	/** @brief Select copy, move or removal for the entire batch. */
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

		/** @brief Selected directory entries and symlink referents protected throughout the batch. */
		std::set<fs::path> protectedSources{};
	};

	/** @brief Snapshot selected source paths before dispatching any transfers. */
	void protectTransferSources(FileOperationOptions& options, const std::unordered_set<int>& indices);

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


	/** @brief Preserve the overwrite decision and original source metadata across a transfer. */
	struct CopyPolicy {
		bool overwrite = true;
		const posix::Stat* original = nullptr;

		/** @brief Check the source before publishing, renaming or deleting it. */
		bool unchanged(const fs::path& path) const;

		/** @brief Apply the overwrite decision atomically for a final rename or a copied file. */
		int publish(int dir, const char* from, const char* to) const {
			return overwrite ? posix::renameat(dir, from, dir, to) : posix::renameNoReplace(dir, from, to);
		}
	};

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
		 * @brief Worker-local structured diagnostics.
		 */
		std::vector<diagnostics::TransferRecord>& records;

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
		CopyPolicy policy{};

		/** @brief Optional batch destination list for conflicts detected at publication. */
		FileOperationProgress* progress = nullptr;

		/** @brief Publish each full batch of 50 transfer diagnostics. */
		void record(diagnostics::TransferRecord entry);

		/** @brief Publish remaining records and reuse the worker buffer. */
		void flush();

		/** @brief Account for one failed task, including observed cancellation. */
		void accountFailure(bool cancelled);
	};

	/**
	 * @brief Copies a file to a temporary destination and renames it on success.
	 */
	bool bufferedCopyWithProgress(
		const fs::path& src,
		const fs::path& dst,
		std::atomic<std::size_t>* completedBytes,
		std::error_code& ec,
		CopyRecovery* recovery = nullptr,
		CopyPolicy policy = {}
	);

	/**
	 * @brief Logs the result of a copy or move and updates operation counters.
	 */
	bool logOperationResult(OperationContext& ctx, const TransferPaths& paths,
	                        bool success, const std::error_code& ec);

	/**
	 * @brief Attempt a rename and account for the full file on success.
	 */
	bool renameTransfer(OperationContext& ctx, const TransferPaths& paths, std::size_t fileSize, std::error_code& ec);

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
