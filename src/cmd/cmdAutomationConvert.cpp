// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.ops.shared.operationResults;
import isocmd.ops.shared.batchExecution;
import isocmd.cmd.cmdAutomation;
import isocmd.core.cancellation;
import isocmd.core.threadCaps;
import isocmd.database.databaseOps;
import isocmd.input.terminalControl;
import isocmd.ops.convert;
import isocmd.proc.process;
import isocmd.threadpool.threadpool;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.display.themes;
import isocmd.ui.info.verbose;

namespace fs = std::filesystem;

using namespace IsoCli;

// ─── Image file discovery (for c2iso) ───────────────────────────────────────────

enum class ImgKind { None, BinImg, Mdf, Nrg, Daa, Uif, B5i, Cdi, Pdi };

/**
 * @brief Map a file extension to the conversion backend that handles it.
 *        BIN/IMG/CCD share the default backend (convertCcdToIso).
 */
static ImgKind classifyImage(const fs::path& p) {

	std::string ext = p.extension().string();
	std::transform(ext.begin(), ext.end(), ext.begin(),
	    [](unsigned char c) {

			return static_cast<char>(std::tolower(c));

		});
	if (ext == ".bin" || ext == ".img" || ext == ".ccd") return ImgKind::BinImg;
	if (ext == ".mdf") return ImgKind::Mdf;
	if (ext == ".nrg") return ImgKind::Nrg;
	if (ext == ".daa" || ext == ".gbi") return ImgKind::Daa;
	if (ext == ".uif") return ImgKind::Uif;
	if (ext == ".b5i" || ext == ".bwi") return ImgKind::B5i;
	if (ext == ".cdi") return ImgKind::Cdi;
	if (ext == ".pdi") return ImgKind::Pdi;
	return ImgKind::None;

}

/**
 * @brief Recursively scan @p dir for convertible disk images.
 *        Same depth/symlink/error semantics as scanDirectoryForISOs().
 */
static void scanDirectoryForImages(const fs::path& dir,
                                   int maxDepth,
                                   int currentDepth,
                                   std::unordered_set<std::string>& out,
                                   bool& hasErrors,
                                   bool silentMode) {

	try {
		for (const auto& entry : fs::directory_iterator(dir)) {
			if (GlobalState::g_operationCancelled.load()) return;
			if (entry.is_symlink()) continue;

			if (entry.is_regular_file()) {
				if (classifyImage(entry.path()) != ImgKind::None)
				    out.insert(fs::canonical(entry.path()).string());
			} else if (entry.is_directory() &&
			           (maxDepth == -1 || currentDepth < maxDepth)) {
				scanDirectoryForImages(entry.path(), maxDepth,
				                       currentDepth + 1,
				                       out, hasErrors, silentMode);
			}
		}
	} catch (const fs::filesystem_error& e) {
		warnMsg(silentMode,
		        std::string("Error scanning directory: ") + e.what(),
		        dir.string());
		hasErrors = true;
	}

}

// ─── Convert branch (c2iso) ─────────────────────────────────────────────────────

/// Represents a conversion task with its target file path and backend kind.
struct ConversionTask {
	std::string path;
	ImgKind kind;
};

/// Collects and validates disk image paths from command-line arguments and directories.
static bool collectAndValidateImages(const ParsedArgs& args,
                                      std::unordered_set<std::string>& images,
                                      bool& hasErrors) {

	std::unordered_set<std::string_view> seenPaths;
	for (const auto& rawPath : args.paths) {
		if (GlobalState::g_operationCancelled.load()) {
			verboseWarn(args.silentMode, "Operation cancelled by user.");
			return true; // Cancelled
		}

		if (!seenPaths.insert(rawPath).second) continue;

		fs::path path(rawPath);

		try {
			if (!fs::exists(path)) {
				warnMsg(args.silentMode, "does not exist, skipping.", rawPath);
				hasErrors = true;

			} else if (fs::is_regular_file(path)) {
				if (classifyImage(path) == ImgKind::None) {
					warnMsg(args.silentMode,
					        "is not a supported image (bin/img/ccd/mdf/nrg/daa/gbi/uif/b5i/bwi/cdi/pdi), skipping.",
					        rawPath);
					hasErrors = true;
				} else {
					images.insert(fs::canonical(path).string());
				}

			} else if (fs::is_directory(path)) {
				disableInput();

				std::string depthDesc = (args.maxDepth == 0)
				    ? std::string("surface scan")
				    : std::string("max depth: ") +
				      (args.maxDepth < 0
				           ? "unlimited"
				           : std::to_string(args.maxDepth));

				verboseInfo(args.silentMode,
				            std::string("Scanning directory ")
				            .append(path.string())
				            .append(" (").append(depthDesc).append(")..."));

				scanDirectoryForImages(path, args.maxDepth, 0,
				                       images, hasErrors, args.silentMode);

			} else {
				warnMsg(args.silentMode,
				        "is not a valid file or directory, skipping.", rawPath);
				hasErrors = true;
			}

		} catch (const fs::filesystem_error& e) {
			warnMsg(args.silentMode,
			        std::string("Error processing path: ") + e.what(), rawPath);
			hasErrors = true;
		}
	}
	return false;

}

/// Executes concurrent conversion workers across prepared tasks.
static void runConvertWorkers(const std::vector<ConversionTask>& tasks,
                              std::atomic<std::size_t>& completedBytes,
                              std::atomic<std::size_t>& completedTasks,
                              std::atomic<std::size_t>& failedTasks,
                              std::atomic<std::size_t>& skippedTasks,
                              std::atomic<std::size_t>& cancelledTasks,
                              std::vector<std::string>& importableOutputs,
                              std::mutex& outMutex) {

	ThreadPool& pool = getStaticThreadPool();
	const std::size_t poolSize = pool.threadCount();

	const std::size_t numThreads = std::min({
		tasks.size(),
		GlobalThreadCaps::CONV_THREAD_CAP,
		poolSize
	});

	std::atomic<std::size_t> nextTask{0};

	BatchExecution batchExecution(pool, numThreads);

	for (std::size_t t = 0; t < numThreads; ++t) {
		batchExecution.submit(
		    [&tasks, &nextTask,
		     &completedBytes, &completedTasks, &failedTasks, &skippedTasks, &cancelledTasks,
		     &importableOutputs, &outMutex]() {

				while (true) {
					const std::size_t i = nextTask.fetch_add(1);

					if (i >= tasks.size())
					    break;

					const auto& task = tasks[i];

					const ConversionMode mode{
						.mdf = task.kind == ImgKind::Mdf,
						.nrg = task.kind == ImgKind::Nrg,
						.daa = task.kind == ImgKind::Daa,
						.uif = task.kind == ImgKind::Uif,
						.b5i = task.kind == ImgKind::B5i,
						.cdi = task.kind == ImgKind::Cdi,
						.pdi = task.kind == ImgKind::Pdi
					};

					const ConversionBatchData batchData{
						.completedBytes = &completedBytes,
						.completedTasks = &completedTasks,
						.failedTasks = &failedTasks,
						.skippedTasks = &skippedTasks,
						.importableOutputPaths = &importableOutputs,
						.outPathsMutex = &outMutex,
						.cancelledTasks = &cancelledTasks
					};

					convertToISO({task.path}, mode, batchData);
				}

			});
	}

	batchExecution.wait();

}

// ------------------------------------------------------------------------- //
// Conversion helpers                                                        //
// ------------------------------------------------------------------------- //

/**
 * @brief Groups supported disk images by conversion backend.
 *
 * Classifies each image according to its format, appends it to the
 * corresponding backend collection, and sorts every collection
 * alphabetically to ensure deterministic processing order.
 *
 * Images that do not match a supported conversion backend are ignored.
 *
 * @param images Set of validated image paths to classify.
 * @param binImg Receives BIN/IMG image paths.
 * @param mdf    Receives MDF image paths.
 * @param nrg    Receives NRG image paths.
 * @param daa    Receives DAA image paths.
 * @param uif    Receives UIF image paths.
 * @param b5i    Receives BlindWrite image paths.
 * @param cdi    Receives DiscJuggler image paths.
 * @param pdi    Receives InstantCopy image paths.
 */
static void groupConversionImages(
    const std::unordered_set<std::string>& images,
    std::vector<std::string>& binImg,
    std::vector<std::string>& mdf,
    std::vector<std::string>& nrg,
    std::vector<std::string>& daa,
    std::vector<std::string>& uif,
    std::vector<std::string>& b5i,
    std::vector<std::string>& cdi,
    std::vector<std::string>& pdi) {

	for (const auto& file : images) {
		switch (classifyImage(file)) {
			case ImgKind::BinImg: binImg.push_back(file); break;
			case ImgKind::Mdf:    mdf.push_back(file); break;
			case ImgKind::Nrg:    nrg.push_back(file); break;
			case ImgKind::Daa:    daa.push_back(file); break;
			case ImgKind::Uif:    uif.push_back(file); break;
			case ImgKind::B5i:    b5i.push_back(file); break;
			case ImgKind::Cdi:    cdi.push_back(file); break;
			case ImgKind::Pdi:    pdi.push_back(file); break;
			default: break;
		}
	}

	for (auto* files : {&binImg, &mdf, &nrg, &daa, &uif, &b5i, &cdi, &pdi})
	    std::sort(files->begin(), files->end());

}

/**
 * @brief Calculates the estimated total output size of conversion tasks.
 *
 * Uses the format-specific size estimation logic for each backend and
 * accumulates the results to determine the total byte count required
 * by the conversion progress display.
 *
 * Returns a minimum value of one byte when the estimated total is zero
 * to prevent division-by-zero conditions in progress calculations.
 *
 * @param binImg BIN/IMG image paths.
 * @param mdf    MDF image paths.
 * @param nrg    NRG image paths.
 * @param daa    DAA image paths.
 * @param uif    UIF image paths.
 * @param b5i    BlindWrite image paths.
 * @param cdi    DiscJuggler image paths.
 * @param pdi    InstantCopy image paths.
 *
 * @return Estimated total output size in bytes, or 1 if the estimate
 *         is zero.
 */
static std::size_t calculateConversionTotalBytes(
    const std::vector<std::string>& binImg,
    const std::vector<std::string>& mdf,
    const std::vector<std::string>& nrg,
    const std::vector<std::string>& daa,
    const std::vector<std::string>& uif,
    const std::vector<std::string>& b5i,
    const std::vector<std::string>& cdi,
    const std::vector<std::string>& pdi) {

	std::size_t totalBytes = 0;

	totalBytes += calculateTotalBytesForConversions(
	    binImg, false, false, false);
	totalBytes += calculateTotalBytesForConversions(
	    mdf, true, false, false);
	totalBytes += calculateTotalBytesForConversions(
	    nrg, false, true, false);
	totalBytes += calculateTotalBytesForConversions(
	    daa, false, false, true);
	totalBytes += calculateTotalBytesForConversions(uif, false, false, false, true);
	totalBytes += calculateTotalBytesForConversions(b5i, false, false, false, false, true);
	totalBytes += calculateTotalBytesForConversions(cdi, false, false, false, false, false, true);
	totalBytes += calculateTotalBytesForConversions(pdi, false, false, false, false, false, false, true);

	return totalBytes == 0 ? 1 : totalBytes;

}

/**
 * @brief Initializes and starts the conversion progress display.
 *
 * Constructs the operation header, clears the terminal scroll buffer,
 * and launches the progress-monitoring thread when silent mode is
 * disabled.
 *
 * The progress thread monitors the supplied atomic counters and
 * completion flag while updating the conversion progress display.
 * The verbose-output flag is shared with the caller so that the
 * progress interface can communicate whether detailed results
 * should be displayed after conversion.
 *
 * In silent mode, no terminal output or background thread is created.
 *
 * @param args          Parsed command-line arguments controlling output.
 * @param completedBytes Atomic counter tracking completed output bytes.
 * @param totalBytes     Estimated total output size in bytes.
 * @param completedTasks Atomic counter tracking successful conversions.
 * @param failedTasks    Atomic counter tracking failed conversions.
 * @param skippedTasks   Atomic counter tracking skipped conversions.
 * @param totalTasks     Total number of conversion tasks.
 * @param isComplete     Atomic flag indicating completion of all workers.
 * @param showVerbose    Shared flag indicating whether detailed results
 *                       should be displayed.
 *
 * @return A joinable progress-monitoring thread when output is enabled,
 *         or a non-joinable thread in silent mode.
 */
static std::thread startConversionProgress(
    const ParsedArgs& args,
    std::atomic<std::size_t>& completedBytes,
    std::size_t totalBytes,
    std::atomic<std::size_t>& completedTasks,
    std::atomic<std::size_t>& failedTasks,
    std::atomic<std::size_t>& skippedTasks,
    std::atomic<std::size_t>& cancelledTasks,
    std::size_t totalTasks,
    std::atomic<bool>& isComplete,
    bool& showVerbose) {

	if (args.silentMode)
	    return {};

	const std::string coloredProcess =
	    std::string(UI::Palette::Orange) + "c2iso" +
	    std::string(UI::Palette::BoldReset);

	std::ostringstream hdr;
	hdr << "\n" << color << " Processing "
	    << (totalTasks == 1 ? "task for " : "tasks for ")
	    << UI::Palette::Orange << "c2iso" << color << "... ("
	    << UI::Palette::Red << "Ctrl+c"
	    << color << ":cancel)\n";

	const std::string header = hdr.str();

	clearScrollBuffer();
	std::cout << header;

	return launchProgressBar(
	    &completedBytes, totalBytes,
	    &completedTasks, &failedTasks, totalTasks,
	    &isComplete, &showVerbose,
	    coloredProcess, header, &skippedTasks, &cancelledTasks);

}

/**
 * @brief Constructs conversion tasks in deterministic processing order.
 *
 * Converts the format-specific image collections into a unified task
 * list, preserving the established backend ordering and the alphabetical
 * ordering of files within each backend.
 *
 * Reserves sufficient capacity before appending tasks to avoid
 * unnecessary vector reallocations.
 *
 * @param binImg BIN/IMG image paths.
 * @param mdf    MDF image paths.
 * @param nrg    NRG image paths.
 * @param daa    DAA image paths.
 * @param uif    UIF image paths.
 * @param b5i    BlindWrite image paths.
 * @param cdi    DiscJuggler image paths.
 * @param pdi    InstantCopy image paths.
 *
 * @return A vector containing all conversion tasks in processing order.
 */
static std::vector<ConversionTask> buildConversionTasks(
    const std::vector<std::string>& binImg,
    const std::vector<std::string>& mdf,
    const std::vector<std::string>& nrg,
    const std::vector<std::string>& daa,
    const std::vector<std::string>& uif,
    const std::vector<std::string>& b5i,
    const std::vector<std::string>& cdi,
    const std::vector<std::string>& pdi) {

	std::vector<ConversionTask> tasks;

	const std::size_t totalTasks =
	    binImg.size() + mdf.size() + nrg.size() +
	    daa.size() + uif.size() + b5i.size() + cdi.size() + pdi.size();

	tasks.reserve(totalTasks);

	auto appendTasks = [&](const std::vector<std::string>& files,
	                       ImgKind kind) {

		for (const auto& file : files)
		    tasks.push_back({file, kind});

	};

	appendTasks(binImg, ImgKind::BinImg);
	appendTasks(mdf,    ImgKind::Mdf);
	appendTasks(nrg,    ImgKind::Nrg);
	appendTasks(daa,    ImgKind::Daa);
	appendTasks(uif,    ImgKind::Uif);
	appendTasks(b5i,    ImgKind::B5i);
	appendTasks(cdi,    ImgKind::Cdi);
	appendTasks(pdi,    ImgKind::Pdi);

	return tasks;

}

/**
 * @brief Displays detailed results of the conversion operation.
 *
 * Outputs completed, skipped, and failed operation messages, followed
 * by a summary of successful, skipped and failed conversions.
 *
 * Detailed output is displayed only when silent mode is disabled and
 * the progress interface has explicitly requested verbose results.
 *
 * Synchronizes terminal output through SyncOutput to prevent
 * interference with other terminal-writing components.
 *
 * @param silentMode     Whether terminal output is suppressed.
 * @param showVerbose    Whether detailed operation results were requested.
 * @param completedTasks Atomic counter containing successful conversions.
 * @param failedTasks    Atomic counter containing failed conversions.
 * @param skippedTasks   Atomic counter containing skipped conversions.
 */
static void displayConversionResults(
    bool silentMode,
    bool showVerbose,
    const std::atomic<std::size_t>& completedTasks,
    const std::atomic<std::size_t>& failedTasks,
    const std::atomic<std::size_t>& skippedTasks) {

	if (silentMode || !showVerbose)
	    return;

	SyncOutput sync;
	clearScrollBuffer();
	std::cout << "\n";

	bool printedGroup = false;
	auto printGroup = [&](const auto& messages) {

		if (messages.empty()) return;
		if (printedGroup) std::cout << "\n";
		printedGroup = true;

		for (const auto& msg : messages)
		    std::cout << formatVerboseLine("c2iso", msg) << UI::Palette::BoldReset << "\n";

	};
	printGroup(verboseSets.operationCompleted);
	printGroup(verboseSets.operationSkipped);
	printGroup(verboseSets.operationFailed);

	std::cout << "\nConversion summary:\n"
	          << " Successful: " << completedTasks.load() << "\n"
	          << " Skipped:    " << skippedTasks.load() << "\n"
	          << " Failed:     " << failedTasks.load()
	          << UI::Palette::Reset << "\n\n";

}

/**
 * @brief Determines the final exit status of the conversion operation.
 *
 * Treats the operation as unsuccessful if any conversion failed,
 * input-path validation reported errors, or a task was cancelled.
 *
 * @param failedTasks Number of failed conversion tasks.
 * @param hasErrors   Whether input-path validation encountered errors.
 * @param cancelled   Whether the operation was cancelled.
 *
 * @return 0 if the operation completed successfully; otherwise 1.
 */
static int getConversionExitStatus(
    std::size_t failedTasks,
    bool hasErrors,
    bool cancelled) {

	return (failedTasks == 0 && !hasErrors && !cancelled) ? 0 : 1;

}

// ------------------------------------------------------------------------- //
// handleConvert                                                              //
// ------------------------------------------------------------------------- //

/**
 * @brief Converts supported disk images into ISO files.
 *
 * Returns immediately with a notice if no paths were supplied.
 * Otherwise validates the supplied input paths, recursively discovers
 * supported disk images according to the configured scan depth, and
 * prepares conversion tasks grouped by their respective backends.
 *
 * Calculates the estimated total output size and initializes the
 * progress display when silent mode is disabled. Conversion tasks
 * are executed concurrently through the shared worker infrastructure,
 * which manages task distribution, conversion progress, and failures.
 *
 * Waits for all conversion workers and the progress-monitoring thread
 * to finish, saves new and existing regular ISO output paths to the database,
 * and optionally displays detailed operation results.
 *
 * @param args Parsed command-line arguments containing input paths,
 *             maximum scan depth, and silent-mode settings.
 *
 * @return 0 if all conversions completed successfully, or if no paths
 *         were given, or if no convertible images were found and no
 *         path errors occurred.
 *         Returns 1 if any input path was invalid, any conversion
 *         failed, or the operation was cancelled.
 */
int handleConvert(const ParsedArgs& args) {

	std::unordered_set<std::string> images;
	bool hasErrors = false;

	if (args.paths.empty()) {
		verboseWarn(args.silentMode, "No files to c2iso.");
		return 0;
	}

	if (collectAndValidateImages(args, images, hasErrors))
	    return 1;

	if (GlobalState::g_operationCancelled.load())
	    verboseWarn(args.silentMode, "Conversion cancelled by user.");

	if (images.empty()) {
		if (GlobalState::g_operationCancelled.load())
		    return 1;

		verboseWarn(args.silentMode,
		            "No convertible image files found.");

		return hasErrors ? 1 : 0;
	}

	// Group and sort images by conversion backend.
	std::vector<std::string> binImg, mdf, nrg, daa, uif, b5i, cdi, pdi;

	groupConversionImages(
	    images, binImg, mdf, nrg, daa, uif, b5i, cdi, pdi);

	verboseInfo(args.silentMode,
	            std::string("Located ")
	            .append(std::to_string(images.size()))
	            .append(" image file")
	            .append(images.size() == 1 ? "" : "s")
	            .append("; Attempting to convert...\n"));

	OperationBatchResults batchResults;
	auto& completedBytes = batchResults.completedBytes;
	auto& completedTasks = batchResults.completedTasks;
	auto& failedTasks = batchResults.failedTasks;
	auto& skippedTasks = batchResults.skippedTasks;
	auto& cancelledTasks = batchResults.cancelledTasks;
	std::atomic<bool> isComplete{false};

	std::vector<std::string> importableOutputs;
	std::mutex outMutex;
	bool showVerbose = false;

	// Calculate estimated output size.
	const std::size_t totalBytes = calculateConversionTotalBytes(
	    binImg, mdf, nrg, daa, uif, b5i, cdi, pdi);

	// Start progress display.
	std::thread barThread = startConversionProgress(
	    args,
	    completedBytes,
	    totalBytes,
	    completedTasks,
	    failedTasks,
	    skippedTasks,
	    cancelledTasks,
	    images.size(),
	    isComplete,
	    showVerbose);

	// Build and execute conversion tasks.
	const auto tasks = buildConversionTasks(
	    binImg, mdf, nrg, daa, uif, b5i, cdi, pdi);

	runConvertWorkers(
	    tasks,
	    completedBytes,
	    completedTasks,
	    failedTasks,
	    skippedTasks,
	    cancelledTasks,
	    importableOutputs,
	    outMutex);

	isComplete.store(true, std::memory_order_release);

	if (barThread.joinable())
	    barThread.join();

	// Import only completed outputs, even if other tasks failed or were cancelled.
	if (!importableOutputs.empty())
	    saveToDatabase(importableOutputs, nullptr);

	// Display detailed results if requested.
	displayConversionResults(
	    args.silentMode,
	    showVerbose,
	    completedTasks,
	    failedTasks,
	    skippedTasks);

	const auto results = batchResults.snapshot();
	return getConversionExitStatus(
	    results.failed,
	    hasErrors,
	    results.cancelled != 0);

}
