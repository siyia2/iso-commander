// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file convert.cppm
 * @brief Image conversion requests, output paths and result reporting.
 */

export module isocmd.operations.convert;

import std;
import isocmd.operations.shared.operationResults;
import isocmd.converters.shared.imageFormat;

export {

	struct ConversionTask {
		std::string path;
		ImageFormat kind;
	};

	/**
	 * @brief The caller selects the worker limit and imports outputs after completion.
	 */
	void runConvertWorkers(const std::vector<ConversionTask>& tasks, std::size_t workers,
		OperationBatchResults& results, std::vector<std::string>& outputs);

	/**
	 * @brief Shared dependencies and output collection for a conversion batch.
	 *
	 * Supplies caller-owned counters and optional new/existing regular ISO output collection.
	 * All pointed-to objects must outlive the conversion batch.
	 *
	 * @note When @c importableOutputPaths is non-null, @c outPathsMutex
	 *       must also be non-null.
	 */
	struct ConversionBatchData {
		std::atomic<std::size_t>* completedBytes = nullptr;
		std::atomic<std::size_t>* completedTasks = nullptr;
		std::atomic<std::size_t>* failedTasks = nullptr;
		std::atomic<std::size_t>* skippedTasks = nullptr;

		std::vector<std::string>* importableOutputPaths = nullptr;
		std::mutex* outPathsMutex = nullptr;

		/**
		 * @brief Cancelled subset of failures.
		 */
		std::atomic<std::size_t>* cancelledTasks = nullptr;
	};

	/**
	 * @brief Batch-converts disk images into ISO format.
	 *
	 * For each source path the ISO is written next to the source with the
	 * source extension retained as a filename suffix (e.g. `disc_daa.iso` for
	 * `disc.daa`). Missing or unreadable sources are recorded as failures, and
	 * jobs whose destination ISO already exists are counted
	 * separately as skipped. Concurrent jobs in this process targeting the same
	 * canonical destination are serialized through conversion and cleanup; unrelated
	 * destinations remain parallel. Remaining jobs are recorded as cancelled after a stop request.
	 *
	 * @param imageFiles Source image paths to convert.
	 * @param mode       Selects the conversion backend.
	 * @param batchData  Caller-owned counters and optional output collection.
	 *                   @c completedTasks, @c failedTasks and @c skippedTasks
	 *                   must be non-null.
	 */
	void convertToISO(
		const std::vector<std::string>& imageFiles,
		ImageFormat mode,
		const ConversionBatchData& batchData);

}
