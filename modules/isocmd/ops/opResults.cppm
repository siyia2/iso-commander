// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file opResults.cppm
 * @brief Batch counters and per-item operation results.
 */

export module isocmd.ops.opResults;

import std;
import isocmd.ops.mountRecords;

export {
	// Shared counters retain the existing progress-bar and backend pointer contracts.
	struct OperationResultCounts {
		std::size_t successful, failed, skipped, cancelled;
	};
	struct OperationBatchResults {
		std::atomic<std::size_t> completedBytes{0};
		std::atomic<std::size_t> completedTasks{0};
		std::atomic<std::size_t> failedTasks{0};
		std::atomic<std::size_t> skippedTasks{0};
		std::atomic<std::size_t> cancelledTasks{0};
		// Read after workers finish for a coherent final summary.
		/**
		 * @brief Read the batch counters into a value object for reporting.
		 */
		OperationResultCounts snapshot() const noexcept {
			return {completedTasks.load(), failedTasks.load(), skippedTasks.load(), cancelledTasks.load()};
		}
	};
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

}
