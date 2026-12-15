// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file processConversions.cpp
 * @brief Interactive conversion batches, progress display and database updates.
 */

// Resolves selected disc images and dispatches conversion jobs with shared progress state.

module isocmd.proc.processConversions;

import std;
import isocmd.converters.shared.imageFormat;
import isocmd.converters.shared.sizeEstimation;
import isocmd.ops.shared.operationResults;
import isocmd.core.cancellation;
import isocmd.core.threadCaps;
import isocmd.database.databaseOps;
import isocmd.input.terminalControl;
import isocmd.input.tokenize;
import isocmd.ops.convert;
import isocmd.ui.bar.progressBar;
import isocmd.threadpool.threadpool;
import isocmd.ui.interface.pausePrompts;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.display.themes;

/**
 * @brief Handles bulk image-to-ISO conversions with threading and progress
 *        visualization.
 *
 * Orchestrates the lifecycle of image conversions (mdf2iso, nrg2iso,
 * daa2iso, ccd2iso) on selected image files, with multi-threaded execution and
 * database synchronization.
 *
 * @par Workflow
 * 1. **Input parsing:** tokenizes the user string to map selections onto the
 *    master file list.
 * 2. **Pre-processing & validation:** determines the thread count as the
 *    smallest of the selected file count, CONV_THREAD_CAP, and the static
 *    pool size (with a floor of 2).
 * 3. **Progress estimation:** computes the total byte size of the selected
 *    files via estimateConversionBatchBytes() and the task count (one per
 *    file).
 * 4. **Execution:** spawns a dedicated thread for the live progress bar and
 *    enqueues at most numThreads workers into the static thread pool. Each
 *    worker pulls the next file index from a shared atomic counter and calls
 *    convertToISO() until none remain. This caps concurrency at
 *    CONV_THREAD_CAP while keeping load balanced, regardless of whether the
 *    file count divides evenly or individual files vary widely in size.
 * 5. **Post-processing & cleanup:** disables signal handlers, joins the
 *    progress thread, and — if importable ISO paths were collected — triggers a
 *    synchronous database update for the output paths before returning.
 *
 * @param input    Raw user input string (indices, ranges, or keywords).
 * @param fileList Master list of image files used for index mapping (passed
 *                 non-const for compatibility with `tokenizeInput`).
 * @param verbose  Toggle for detailed per-file progress output; also receives
 *                 the user's answer to the verbose prompt.
 * @param mode Conversion backend selection.
 */
void processInputForConversions(const std::string& input,
	std::vector<std::string>& fileList,
	ImageFormat mode, bool& verbose)
{

	std::vector<std::string> importableOutputPaths;
	setupSignalHandlerCancellations();

	const MainTheme* theme = getActiveTheme();
	const bool isOrig = (globalTheme == "original");

	GlobalState::g_operationCancelled.store(false);
	std::unordered_set<int> processedIndices;

	if (!(input.empty() || std::all_of(input.begin(), input.end(), [](unsigned char ch) {

		return std::isspace(ch);}))) {
		tokenizeInput(input, fileList, processedIndices);
	} else return;

	if (processedIndices.empty()) {
		auto render = [&] {

			SyncOutput sync;
			clearScrollBuffer();
			std::cout << "\n" << (isOrig ? UI::Palette::Red : theme->secondary)
			          << "No valid input provided." << UI::Palette::BoldReset << "\n";

		};

		pressEnterToReturnWithRepaint(render);
		return;
	}

	ThreadPool& pool = getStaticThreadPool();
	const std::size_t numThreads = std::max(std::size_t(2),
		std::min({processedIndices.size(), GlobalThreadCaps::CONV_THREAD_CAP,
			pool.threadCount()}));

	std::vector<std::string> filesToProcess;
	filesToProcess.reserve(processedIndices.size());
	for (int idx : processedIndices)
		filesToProcess.push_back(fileList[idx - 1]);
	const std::size_t totalBytes = estimateConversionBatchBytes(
		filesToProcess, mode);

	std::vector<ConversionTask> tasks;
	tasks.reserve(filesToProcess.size());
	for (auto& path : filesToProcess)
		tasks.push_back({std::move(path), mode});
	BatchProgress progress(ProgressMode::Conversion, imageInfo(mode).operation, tasks.size(), totalBytes,
		verbose);
	runConvertWorkers(tasks, numThreads, progress.results, importableOutputPaths);
	progress.finish();

	if (!importableOutputPaths.empty())
		saveToDatabase(importableOutputPaths, nullptr);

}
