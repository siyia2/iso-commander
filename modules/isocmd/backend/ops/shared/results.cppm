// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file results.cppm
 * @brief Batch counters and per-item operation results.
 */

export module isocmd.backend.ops.shared.results;

import std;
import isocmd.backend.ops.mounts.paths;
import isocmd.backend.ops.shared.diagnostics;

export {
	/** @brief Final task counts. Cancelled mount, unmount and conversion entries also count as failures. */
	struct OperationResultCounts {
		std::size_t successful, failed, skipped, cancelled;
	};
	/** @brief Atomic progress counters shared by workers and the renderer. */
	struct OperationBatchResults {
		std::atomic<std::size_t> completedBytes{0};
		std::atomic<std::size_t> completedTasks{0};
		std::atomic<std::size_t> failedTasks{0};
		std::atomic<std::size_t> skippedTasks{0};
		std::atomic<std::size_t> cancelledTasks{0};
		/**
		 * @brief Read the counters after workers finish for a coherent final summary.
		 */
		OperationResultCounts snapshot() const noexcept {
			return {completedTasks.load(), failedTasks.load(), skippedTasks.load(), cancelledTasks.load()};
		}
	};
	/**
	 * @brief Return a monotonic timestamp in nanoseconds for measuring elapsed time.
	 * Uses a steady clock for elapsed-time measurements, not wall-clock time.
	 */
	std::int64_t monotonicNowNs();

	/**
	 * @brief Holds verbose output sets for operation results and user input.
	 *
	 * @details Four sets deduplicate formatted messages and input errors.
	 * Separate vectors retain mount, unmount, transfer and conversion records
	 * for deferred formatting by the frontend.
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

		/** @brief Transfer outcomes retained for deferred frontend formatting. */
		std::vector<diagnostics::TransferRecord> transferRecords;

		/** @brief Conversion outcomes retained for deferred frontend formatting. */
		std::vector<diagnostics::ConversionRecord> conversionRecords;
	};

	/** @brief Own the result sets and serialize publication from concurrent workers. */
	class VerboseResultStore {
		VerboseSets sets_;
		std::mutex mutex_;
		friend struct BatchReporter;

	public:
		/** @brief Borrow results after workers finish, or read input errors on the UI thread. */
		const VerboseSets& view() const { return sets_; }
		/** @brief Discard all results when no worker is publishing. */
		void clear();
		/** @brief Reset only the current prompt's validation errors on the UI thread. */
		void clearInputErrors() { sets_.uniqueErrorTokenMessages.clear(); }
		/** @brief Deduplicate a validation message on the UI thread. */
		void addInputError(std::string message) { sets_.uniqueErrorTokenMessages.insert(std::move(message)); }
		/** @brief Publish a single failure under the result lock. */
		void addFailure(std::string message) {
			std::lock_guard lock(mutex_);
			sets_.operationFailed.insert(std::move(message));
		}
		/** @brief Move mount, unmount, transfer or conversion records into the shared store under one lock. */
		template<class Record>
		void publish(std::vector<Record>& records) {
			std::lock_guard lock(mutex_);
			auto& target = [&]() -> auto& {
				if constexpr (std::is_same_v<Record, MountRecord>) {
					return sets_.mountRecords;
				} else if constexpr (std::is_same_v<Record, UmountRecord>) {
					return sets_.umountRecords;
				} else if constexpr (std::is_same_v<Record, diagnostics::TransferRecord>) {
					return sets_.transferRecords;
				} else {
					static_assert(std::is_same_v<Record, diagnostics::ConversionRecord>);
					return sets_.conversionRecords;
				}
			}();
			target.insert(target.end(), std::make_move_iterator(records.begin()),
				std::make_move_iterator(records.end()));
		}
	};

	/** @brief Shared destination for ordinary operation diagnostics. */
	extern VerboseResultStore verboseResults;

	/** @brief Release batch results after workers, summaries and interactive repaints finish. */
	class ScopedVerboseResults {
	public:
		ScopedVerboseResults() = default;
		ScopedVerboseResults(const ScopedVerboseResults&) = delete;
		ScopedVerboseResults& operator=(const ScopedVerboseResults&) = delete;
		~ScopedVerboseResults() { verboseResults.clear(); }
	};

	/**
	 * @brief Buffer worker messages and publish all categories under a single lock.
	 * Call flush() before the worker returns. The alternate constructor redirects successes and errors only.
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
		/** @brief Publish all categories to the shared result store. */
		BatchReporter() = default;
		/** @brief Return the per-category threshold for flushing all pending messages. */
		std::size_t batchLimit() const { return limit; }
		/** @brief Borrow custom success and failure sets and their mutex. Skips still use the shared store. */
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
}
