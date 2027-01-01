// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file convert.cppm
 * @brief Image conversion requests, output paths and result reporting.
 */

export module isocmd.backend.ops.convert;

import std;
import isocmd.backend.ops.shared.results;
import isocmd.backend.converters.shared.imageFormat;

export {
	/** @brief Pair an input path with its selected conversion backend. */
	struct ConversionTask {
		std::string path;
		ImageFormat kind;
	};

	/**
	 * @brief The caller selects the worker limit and imports outputs after completion.
	 */
	void runConvertWorkers(const std::vector<ConversionTask>& tasks, std::size_t workers,
		OperationBatchResults& results, std::vector<std::string>& outputs, bool silentMode = false);

	/** @brief Borrow the counters and synchronized output collection until all workers join. */
	struct ConversionBatchData {
		OperationBatchResults& results;
		std::vector<std::string>& importableOutputPaths;
		std::mutex& outPathsMutex;
		bool silentMode = false;
	};

	/**
	 * @brief Batch-converts disk images into ISO format.
	 *
	 * For each source path the ISO is written next to the source with the
	 * source extension retained as a filename suffix (e.g. `disc_daa.iso` for
	 * `disc.daa`). Missing or unreadable sources are recorded as failures, and
	 * existing destination entries are skipped. Only regular files are
	 * collected for import on a skip. The output mutex protects the path
	 * collection only. Callers must avoid concurrent writes to the same target.
	 * Remaining jobs are counted as cancelled after a stop request.
	 *
	 * @param imageFiles Source image paths to convert.
	 * @param mode       Selects the conversion backend.
	 * @param batchData  Caller-owned counters and output collection.
	 */
	void convertToISO(
		const std::vector<std::string>& imageFiles,
		ImageFormat mode,
		const ConversionBatchData& batchData);
}
