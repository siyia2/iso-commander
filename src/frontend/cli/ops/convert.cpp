// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file convert.cpp
 * @brief Command-line conversion requests and import of completed ISO images.
 */

module isocmd.frontend.cli.automation;

import std;
import isocmd.backend.converters.shared.descriptors;
import isocmd.backend.text.sort;
import isocmd.backend.search.images.discovery;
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
 * @brief ImageFormat declaration order matches the historical CLI dispatch order.
 */
static std::vector<ConversionTask> planConversions(const InputSet& images, std::size_t& bytes) {
	std::array<std::vector<std::string>, std::size(imageFormats)> groups;
	static_assert(static_cast<std::size_t>(ImageFormat::Pdi) + 1 == std::size(imageFormats));
	for (const auto& file : images) {
		if (const auto kind = classifyImagePath(file, nullptr, {}, true)) {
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

/** @brief Run selected conversions, register outputs and report input or worker failures. */
static int executeConversionBatch(const ParsedArgs& args, const InputSet& images, bool hasErrors) {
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

/** @brief Validate and filter conversion inputs before dispatching a nonempty batch. */
int handleConvert(const ParsedArgs& args) {
	InputSet images;
	bool hasErrors = false;
	bool noScanDir = true;

	if (args.paths.empty()) {
		verboseWarn(args.silentMode, "No files to c2iso.", args.depthWarning);
		return 0;
	}

	if (collectInputs(
			args, images, hasErrors, [](const fs::path& p) {
				return classifyImagePath(p.native()) || (classifyImagePath(p.native(), nullptr, {}, true) &&
					!isocmd_descriptors::members(p.string()).empty());
			},
			"is not a supported image (bin/img/mdf/nrg/daa/gbi/uif/b5i/bwi/cdi/pdi), skipping.", &noScanDir)) {
		return 1;
	}

	if (GlobalState::g_operationCancelled.load()) {
		verboseWarn(args.silentMode, "Conversion cancelled by user.");
		return 1;
	}

	if (images.empty()) {
		if (GlobalState::g_operationCancelled.load()) {
			return 1;
		}
		verboseWarn(args.silentMode, "No convertible image files found.",
			!noScanDir || hasErrors || args.depthWarning);
		return hasErrors ? 1 : 0;
	}

	return executeConversionBatch(args, images, hasErrors);
}
