// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file convert.cpp
 * @brief Command-line conversion requests and import of completed ISO images.
 */

module isocmd.frontend.cli.automation;

import std;
import isocmd.backend.text.sort;
import isocmd.frontend.util.output.bar.progress;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.converters.shared.sizeEstimation;
import isocmd.backend.ops.shared.results;
import isocmd.backend.infra.cancellation;
import isocmd.backend.threadpool.threadCaps;
import isocmd.backend.database.storage;
import isocmd.backend.ops.convert;
import isocmd.backend.threadpool.threadpool;

namespace fs = std::filesystem;

using namespace IsoCli;

/**
 * Image file discovery (for c2iso)
 */

/**
 * @brief Extract a lowercase file extension without its leading dot.
 */
static std::string conversionExtension(const fs::path& p) {
	std::string ext = p.extension().string();
	for (char& ch : ext) {
		ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	}
	return ext.empty() ? ext : ext.substr(1);
}

/**
 * @brief Map a normalized extension to its conversion backend.
 */
static std::optional<ImageFormat> classifyImage(const fs::path& p) {
	return conversionFormat(conversionExtension(p));
}

/**
 * @brief ImageFormat declaration order matches the historical CLI dispatch order.
 */
static std::vector<ConversionTask> planConversions(const InputSet& images, std::size_t& bytes) {
	std::array<std::vector<std::string>, std::size(imageFormats)> groups;
	static_assert(static_cast<std::size_t>(ImageFormat::Pdi) + 1 == std::size(imageFormats));
	for (const auto& file : images) {
		if (const auto kind = classifyImage(file)) {
			groups[static_cast<std::size_t>(*kind)].push_back(file);
		}
	}

	std::vector<ConversionTask> tasks;

	tasks.reserve(images.size());
	bytes = 0;
	for (std::size_t i = 0; i < groups.size(); ++i) {
		auto& files = groups[i];
		if (files.empty()) {
			continue;
		}
		const auto kind = static_cast<ImageFormat>(i);
		sortStringsLexically(files);
		bytes += estimateConversionBatchBytes(files, kind);
		for (auto& file : files) {
			tasks.push_back({std::move(file), kind});
		}
	}
	if (!bytes) {
		bytes = 1;
	}
	return tasks;
}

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
	bool noScanDir = true;

	if (args.paths.empty()) {
		verboseWarn(args.silentMode, "No files to c2iso.", args.depthWarning);
		return 0;
	}

	if (collectInputs(
			args, images, hasErrors, [](const fs::path& p) { return classifyImage(p).has_value(); },
			"is not a supported image (bin/img/mdf/nrg/daa/gbi/uif/b5i/bwi/cdi/pdi), skipping.", &noScanDir)) {
		return 1;
	}

	if (GlobalState::g_operationCancelled.load()) {
		verboseWarn(args.silentMode, "Conversion cancelled by user.");
		return 1;
	}

	// Filter canonical paths before estimating sizes or scheduling any work.
	if (!args.conversionExtensions.empty()) {
		std::erase_if(images, [&args](const auto& file) {
			return !args.conversionExtensions.contains(conversionExtension(file));
		});
	}

	if (images.empty()) {
		verboseWarn(args.silentMode, "No convertible image files found.",
			!noScanDir || hasErrors || args.depthWarning);
		return hasErrors ? 1 : 0;
	}

	// Group and sort images by conversion backend.
	if (hasErrors && !args.silentMode) {
		std::cerr << '\n';
	}
	announceBatch(args.silentMode, images.size(), "image file", "convert");
	std::size_t bytes;
	const auto tasks = planConversions(images, bytes);
	std::vector<std::string> outputs;
	ScopedVerboseResults batchResults;
	bool verbose = false;
	BatchProgress progress(ProgressMode::Cli, "c2iso", images.size(), bytes, verbose, args.silentMode);
	auto& r = progress.results;
	const auto workers =
		std::min({tasks.size(), GlobalThreadCaps::CONV_THREAD_CAP, getStaticThreadPool().threadCount()});
	runConvertWorkers(tasks, workers, r, outputs, args.silentMode);
	progress.finish();
	if (!outputs.empty()) {
		saveToDatabase(outputs);
	}
	const auto counts = r.snapshot();
	if (!args.silentMode && verbose) {
		printSummary("c2iso", counts);
	}
	return counts.failed || hasErrors || counts.cancelled ? 1 : 0;
}
