// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file convert.cpp
 * @brief Processes interactive user input into image conversion batches,
 *        coordinating execution, progress and result collection.
 */

/**
 * Resolves selected disc images and dispatches conversion jobs with shared progress state.
 */

module isocmd.frontend.tui.ops.convert;

import std;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.converters.shared.sizeEstimation;
import isocmd.backend.infra.cancellation;
import isocmd.backend.threadpool.threadCaps;
import isocmd.backend.database.storage;
import isocmd.backend.search.images.discovery;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.tui.input.parsing.tokenize;
import isocmd.backend.ops.convert;
import isocmd.frontend.util.output.bar.progress;
import isocmd.backend.threadpool.threadpool;
import isocmd.frontend.util.prompts.pause;
import isocmd.frontend.util.terminal.syncOutput;
import isocmd.frontend.util.display.themes;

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
 *    master file list. Selected split-image members become one logical job.
 * 2. **Pre-processing & validation:** determines the thread count as the
 *    smallest of the selected file count, CONV_THREAD_CAP, and the static
 *    pool size (with a floor of 2).
 * 3. **Progress estimation:** computes the total byte size of the selected
 *    files via estimateConversionBatchBytes() and the task count (one per
 *    file).
 * 4. **Execution:** BatchProgress starts the renderer. runConvertWorkers()
 *    submits numThreads jobs to the shared pool. Each worker claims indices
 *    from an atomic counter and calls convertToISO() for each claimed file.
 * 5. **Post-processing & cleanup:** BatchProgress::finish() ignores SIGINT
 *    and joins the renderer. The controller then saves any importable ISO
 *    paths to the database in one synchronous update.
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
	ImageFormat mode, bool& verbose) {
	std::vector<std::string> importableOutputPaths;
	setupSignalHandlerCancellations();

	const MainTheme* theme = getActiveTheme();
	const bool isOrig = (globalTheme == "original");

	GlobalState::g_operationCancelled.store(false);
	std::unordered_set<int> processedIndices;

	if (!(input.empty() || std::all_of(input.begin(), input.end(), [](unsigned char ch) {
		return std::isspace(ch);}))) {
		tokenizeInput(input, fileList, processedIndices);
	} else {
		return;
	}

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

	std::vector<std::string> filesToProcess;
	filesToProcess.reserve(processedIndices.size());
	for (int idx : processedIndices) {
		filesToProcess.push_back(fileList[idx - 1]);
	}
	ImageMemberGroups selectedMembers;
	if (mode == ImageFormat::Ccd || mode == ImageFormat::Mdf || mode == ImageFormat::B5i) {
		std::unordered_set<std::string> selected(filesToProcess.begin(), filesToProcess.end());
		groupImageOperands(selected, mode, &selectedMembers);
		filesToProcess.assign(selected.begin(), selected.end());
	}

	ThreadPool& pool = getStaticThreadPool();
	const std::size_t numThreads = std::max(std::size_t(2),
		std::min({filesToProcess.size(), GlobalThreadCaps::CONV_THREAD_CAP,
			pool.threadCount()}));

	const std::size_t totalBytes = estimateConversionBatchBytes(
		filesToProcess, mode);

	std::vector<ConversionTask> tasks;
	tasks.reserve(filesToProcess.size());
	for (auto& path : filesToProcess) {
		const auto members = selectedMembers.find(path);
		tasks.push_back({std::move(path), mode, members == selectedMembers.end() ?
			std::vector<std::string>{} : std::move(members->second)});
	}
	BatchProgress progress(ProgressMode::Conversion, imageInfo(mode).operation, tasks.size(), totalBytes,
		verbose);
	runConvertWorkers(tasks, numThreads, progress.results, importableOutputPaths);
	progress.finish();

	if (!importableOutputPaths.empty()) {
		saveToDatabase(importableOutputPaths);
	}
}
