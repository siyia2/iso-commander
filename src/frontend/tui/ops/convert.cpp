// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file convert.cpp
 * @brief Processes interactive user input into image conversion batches,
 *        coordinating execution, progress and result collection.
 */

module isocmd.frontend.tui.ops.convert;

import std;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.converters.shared.sizeEstimation;
import isocmd.backend.infra.cancellation;
import isocmd.backend.threadpool.threadCaps;
import isocmd.backend.database.storage;
import isocmd.frontend.util.output.verbose;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.tui.input.parsing.tokenize;
import isocmd.backend.ops.convert;
import isocmd.frontend.util.output.bar.progress;
import isocmd.backend.threadpool.threadpool;

/**
 * @brief Estimate the selected files before moving their paths into tasks. Join workers and finish
 * progress before importing the output paths in a single database update.
 */
void processInputForConversions(const std::string& input,
	const std::vector<std::string>& fileList,
	ImageFormat mode, bool& verbose) {
	std::vector<std::string> importableOutputPaths;
	setupSignalHandlerCancellations();

	GlobalState::g_operationCancelled.store(false);
	std::unordered_set<int> processedIndices;

	if (std::ranges::all_of(input, [](unsigned char ch) { return std::isspace(ch); })) {
		return;
	}
	tokenizeInput(input, fileList.size(), processedIndices);
	if (processedIndices.empty()) {
		renderNoValidInputNotice();
		return;
	}

	ThreadPool& pool = getStaticThreadPool();
	const std::size_t numThreads = std::max(std::size_t(2),
		std::min({processedIndices.size(), GlobalThreadCaps::CONV_THREAD_CAP,
			pool.threadCount()}));

	std::vector<std::string> filesToProcess;
	filesToProcess.reserve(processedIndices.size());
	for (int idx : processedIndices) {
		filesToProcess.push_back(fileList[idx - 1]);
	}
	const std::size_t totalBytes = estimateConversionBatchBytes(
		filesToProcess, mode);

	std::vector<ConversionTask> tasks;
	tasks.reserve(filesToProcess.size());
	for (auto& path : filesToProcess) {
		tasks.push_back({std::move(path), mode});
	}
	BatchProgress progress(ProgressMode::Conversion, imageInfo(mode).operation, tasks.size(), totalBytes,
		verbose);
	runConvertWorkers(tasks, numThreads, progress.results, importableOutputPaths);
	progress.finish();

	if (!importableOutputPaths.empty()) {
		saveToDatabase(importableOutputPaths);
	}
}
