// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file workflow.cpp
 * @brief Command-line input collection, batch execution and result reporting.
 *
 * Mount and unmount workers claim paths from a sorted list. After cancellation,
 * remaining paths are accounted for once the workers finish.
 */

module isocmd.frontend.cli.automation;

import std;
import isocmd.backend.search.reporting;
import isocmd.backend.search.images.discovery;
import isocmd.backend.text.sort;
import isocmd.backend.database.storage;
import isocmd.backend.text.strings;
import isocmd.frontend.util.output.bar.progress;
import isocmd.backend.ops.mounts.paths;
import isocmd.frontend.util.display.diagnostics;
import isocmd.frontend.util.output.verbose;
import isocmd.frontend.util.terminal.syncOutput;
import isocmd.backend.ops.shared.results;
import isocmd.backend.threadpool.workerGroup;
import isocmd.backend.infra.cancellation;
import isocmd.backend.threadpool.threadCaps;
import isocmd.frontend.util.terminal.control;
import isocmd.backend.ops.mounts.mount;
import isocmd.backend.ops.mounts.umount;
import isocmd.backend.threadpool.threadpool;
import isocmd.frontend.util.display.themes;

namespace fs = std::filesystem;

using namespace IsoCli;

/**
 * Palette helpers
 */

/**
 * @brief Print a bold/reset-coloured informational line to stdout.
 *        Unless silentMode is set, print BoldReset and a newline before the message.
 */
void IsoCli::verboseInfo(bool silentMode, std::string_view msg) {
	if (silentMode) {
		return;
	}
	std::cout << UI::Palette::BoldReset << "\n" << msg;
}

/** @brief Assemble the message fragments only when output is enabled. */
void IsoCli::verboseInfo(bool silentMode, std::initializer_list<std::string_view> parts) {
	if (silentMode) {
		return;
	}
	std::string message;
	appendText(message, parts);
	verboseInfo(silentMode, message);
}

/**
 * @brief Print a themed warning notice to stdout and append a blank line.
 *        Gated by silentMode.
 */
void IsoCli::verboseWarn(bool silentMode, std::string_view msg, bool afterOutput) {
	if (silentMode) {
		return;
	}
	const PrintListTheme c = getListColors();
	std::cout << c.num << (afterOutput ? "\n\n" : "\n") << msg << UI::Palette::Reset << "\n\n";
}

/**
 * @brief Emit a coloured warning to stderr, gated by silentMode.
 *
 * Prints the optional path in the list theme’s index colour, followed by the reason.
 * Pass an empty @p path to omit the quoted-path segment entirely.
 * Adds a terminating period if needed. The next message or final report closes the line.
 */
void IsoCli::warnMsg(bool silentMode, std::string_view reason, std::string_view path) {
	if (silentMode) {
		return;
	}
	const PrintListTheme c = getListColors();
	std::cerr << c.num << "\n" << "Warning: ";
	if (!path.empty()) {
		std::cerr << "'" << c.indexA << terminalText(path) << c.num << "' ";
	}
	std::cerr << reason;
	if (!reason.empty() && reason.back() != '.') {
		std::cerr << '.';
	}
	std::cerr << UI::Palette::Reset;
}

/** @brief Report a filesystem exception using the shared CLI warning format. */
void IsoCli::warnFilesystemError(bool silentMode, std::string_view prefix,
	const fs::filesystem_error& error, std::string_view path) {
	if (silentMode) {
		return;
	}
	std::string reason;
	appendText(reason, {prefix, terminalText(error.what())});
	warnMsg(silentMode, reason, path);
}

/**
 * @brief Emit a coloured error to stderr.
 *        Always shown regardless of silentMode.
 */
void IsoCli::errMsg(std::string_view msg) {
	const PrintListTheme c = getListColors();
	std::cerr << c.indexA << "\n" << "Error: " << msg << UI::Palette::Reset << "\n\n";
}

/** @brief Follow an explicit directory link but keep file and broken links identifiable. */
static fs::file_status pathOperandStatus(const fs::path& path) {
	const auto entry = fs::symlink_status(path);
	if (fs::is_symlink(entry)) {
		std::error_code ec;
		const auto target = fs::status(path, ec);
		if (fs::is_directory(target)) {
			return target;
		}
	}
	return entry;
}

/** @brief Recursion skips all links below the explicit directory root. */
static void scanDirectory(const fs::path& dir, const ParsedArgs& args, int depth, InputSet& files,
	bool& hasErrors) {
	try {
		for (const auto& entry : fs::directory_iterator(dir)) {
			if (GlobalState::g_operationCancelled.load()) {
				return;
			}
			if (entry.is_symlink()) {
				continue;
			}
			if (entry.is_regular_file()) {
				if (matchesExtension(filenameExtension(entry.path().native()), ".iso")) {
					files.insert(fs::canonical(entry.path()).string());
				}
			} else if (entry.is_directory() && (args.maxDepth == -1 || depth < args.maxDepth)) {
				scanDirectory(entry.path(), args, depth + 1, files, hasErrors);
			}
		}
	} catch (const fs::filesystem_error& e) {
		warnFilesystemError(args.silentMode, "Error scanning directory: ", e, dir.native());
		hasErrors = true;
	}
}

/** @brief Describe the requested directory and recursion limit. */
static void announceScan(const ParsedArgs& args, std::string_view path) {
	if (args.silentMode) {
		return;
	}
	const std::string depth = args.maxDepth == 0 ? "surface scan"
		: "max depth: " + (args.maxDepth < 0 ? "unlimited" : std::to_string(args.maxDepth));
	verboseInfo(false, {"Scanning directory ", path, " (", depth, ")..."});
}

/** @brief Share scan announcements and deferred errors across import and conversion. */
void IsoCli::scanRoots(const ParsedArgs& args, std::vector<std::string>& roots, bool& hasErrors,
	const std::function<void(const SearchCallbacks&)>& search) {
	if (roots.empty() || GlobalState::g_operationCancelled.load()) {
		return;
	}
	sortStringsLexically(roots);
	roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
	if (!args.silentMode) {
		if (hasErrors) {
			std::cerr << '\n';
		}
		for (const auto& root : roots) {
			announceScan(args, root);
		}
		std::cout.flush();
	}

	std::mutex errorMutex;
	std::set<std::string> errors;
	SearchCallbacks callbacks;
	callbacks.error = [&](std::string_view root, std::string_view detail) {
		std::lock_guard lock(errorMutex);
		hasErrors = true;
		if (!args.silentMode) {
			std::string message;
			appendText(message, {"Error traversing path: ", root, " - ", detail});
			errors.insert(std::move(message));
		}
	};
	search(callbacks);
	if (!errors.empty() && !GlobalState::g_operationCancelled.load()) {
		const auto theme = getDatabaseTheme();
		for (const auto& message : errors) {
			std::cerr << "\n\n" << theme.red << message << theme.reset;
		}
	}
}

/** @brief Filter canonical operands and combine them with matching directory results. */
static void collectConversionImages(const ParsedArgs& args, InputSet& files, bool& hasErrors,
	std::vector<std::string>& conversionRoots) {
	// Directory discovery applies the same exact suffix filter during traversal.
	if (!args.conversionExtensions.empty()) {
		std::erase_if(files, [&](const auto& file) {
			return !classifyImagePath(file, &args.conversionExtensions);
		});
	}
	if (!conversionRoots.empty()) {
		scanRoots(args, conversionRoots, hasErrors, [&](const SearchCallbacks& callbacks) {
			auto found = discoverImageFiles(conversionRoots, args.maxDepth, callbacks, args.conversionExtensions);
			mergeImagePaths(files, std::move(found));
		});
	}
}

/**
 * @brief Visit eligible paths once per distinct argument spelling.
 *
 * Directories pass through to the caller. Conversion accepts supported image
 * suffixes while import and mount require ISO files. Invalid operands set
 * @p hasErrors and processing continues even when warnings are silent.
 * @return True only when cancellation interrupts the operand loop.
 */
static bool visitPathOperands(const ParsedArgs& args, bool& hasErrors, auto visit) {
	const bool convert = args.action == CliAction::Convert;
	std::unordered_set<std::string_view> seen;
	for (const auto& raw : args.paths) {
		if (GlobalState::g_operationCancelled.load()) {
			return true;
		}
		if (!seen.insert(raw).second) {
			continue;
		}
		fs::path path(raw);
		try {
			const auto status = pathOperandStatus(path);
			if (fs::is_symlink(status)) {
				warnMsg(args.silentMode, "is a symbolic link, skipping.", raw);
			} else if (!fs::exists(status)) {
				warnMsg(args.silentMode, "does not exist, skipping.", raw);
			} else if (!fs::is_directory(status) && !fs::is_regular_file(status)) {
				warnMsg(args.silentMode, "is not a valid file or directory, skipping.", raw);
			} else if (fs::is_regular_file(status) && !(convert ? classifyImagePath(raw).has_value()
			                                                   : matchesExtension(filenameExtension(raw), ".iso"))) {
				warnMsg(args.silentMode, convert
					? "is not a supported image (bin/img/mdf/nrg/daa/gbi/uif/b5i/bwi/cdi/pdi), skipping."
					: "is not an ISO file, skipping.", raw);
			} else {
				visit(path, fs::is_directory(status));
				continue;
			}
		} catch (const fs::filesystem_error& e) {
			warnFilesystemError(args.silentMode, "Error processing path: ", e, raw);
		}
		hasErrors = true;
	}
	return false;
}

void IsoCli::collectImportInputs(const ParsedArgs& args, std::vector<std::string>& roots,
	std::vector<std::string>& files, bool& hasErrors) {
	visitPathOperands(args, hasErrors, [&](const fs::path& path, bool directory) {
		if (auto normalized = normalizeIsoSearchPath(fs::absolute(path).native())) {
			(directory ? roots : files).push_back(std::move(*normalized));
		} else {
			warnMsg(args.silentMode, "could not be resolved, skipping.", path.native());
			hasErrors = true;
		}
	});
}

bool IsoCli::collectInputs(const ParsedArgs& args, InputSet& files, bool& hasErrors, bool& noScanDir) {
	std::vector<std::string> conversionRoots;
	const bool interrupted = visitPathOperands(args, hasErrors, [&](const fs::path& path, bool directory) {
		if (!directory) {
			files.insert(fs::canonical(path).string());
			return;
		}
		if (args.action == CliAction::Convert) {
			conversionRoots.push_back(fs::canonical(path).string());
		} else {
			disableInput();
			announceScan(args, path.native());
			scanDirectory(path, args, 0, files, hasErrors);
		}
		noScanDir = false;
	});
	if (interrupted) {
		verboseWarn(args.silentMode, "Operation cancelled by user.");
		return true;
	}
	if (args.action == CliAction::Convert) {
		collectConversionImages(args, files, hasErrors, conversionRoots);
	}
	return false;
}

/**
 * @brief Schedule sorted mount or unmount requests and account for unclaimed paths on cancellation.
 */
static void runMountBatch(const InputSet& inputs, bool mounting, bool silent, OperationBatchResults& r) {
	std::vector<std::string> paths(inputs.begin(), inputs.end());
	sortStringsLexically(paths);
	auto process = [&](const std::vector<std::string>& batch) {
		if (mounting) {
			mountIsoFiles(batch, &r.completedTasks, &r.failedTasks, &r.skippedTasks, silent,
				&r.cancelledTasks);
		} else {
			unmountISO(batch, &r.completedTasks, &r.failedTasks, silent, &r.cancelledTasks);
		}
	};
	auto& pool = getStaticThreadPool();
	const auto cap = mounting ? GlobalThreadCaps::MOUNT_THREAD_CAP : GlobalThreadCaps::UMOUNT_THREAD_CAP;
	const auto workers = std::min({paths.size(), cap, pool.threadCount()});
	std::atomic<std::size_t> next{0};
	WorkerGroup<void> jobs(pool, workers);
	for (std::size_t t = 0; t < workers; ++t) {
		jobs.submit([&] {
			while (!GlobalState::g_operationCancelled.load()) {
				const auto i = next.fetch_add(1);
				if (i >= paths.size()) {
					break;
				}
				process({paths[i]});
				r.completedBytes.fetch_add(1);
			}
		});
	}
	jobs.wait();
	// The backend records unclaimed paths as cancelled after workers drain.
	const auto first = next.load();
	if (GlobalState::g_operationCancelled.load() && first < paths.size()) {
		process(std::vector<std::string>(paths.begin() + first, paths.end()));
	}
}

/**
 * @brief Keep the same grouping and blank lines for both compact records and stored messages.
 */
void IsoCli::printSummary(std::string_view operation, const OperationResultCounts& counts) {
	SyncOutput sync;
	clearScrollBuffer();
	std::cout << "\n";
	const bool unmount = operation == "umount";
	bool printedGroup = false;
	auto group = [&](MountRecKind kind) {
		bool first = true;
		auto emit = [&](std::string_view line) {
			if (first && printedGroup) {
				std::cout << "\n";
			}
			first = false;
			printedGroup = true;
			std::cout << formatVerboseLine(operation, line) << UI::Palette::BoldReset << "\n";
		};
		forEachResultLine(kind, emit);
		if (operation == "mount") {
			forEachMountLine(kind, emit);
		}
		if (unmount) {
			forEachUmountLine(kind == MountRecKind::Completed, emit);
		}
	};
	group(MountRecKind::Completed);
	if (!unmount) {
		group(MountRecKind::Skipped);
	}
	group(MountRecKind::Failed);

	const auto title = unmount ? "Unmount" : operation == "mount" ? "Mount" : "Conversion";
	std::cout << "\n" << title << " summary:\n Successful: " << counts.successful << "\n";
	if (!unmount) {
		std::cout << " Skipped:    " << counts.skipped << "\n";
	}
	std::cout << " Failed:     " << counts.failed << UI::Palette::Reset << "\n\n";
}

/** @brief Report the validated input count and requested operation unless silent. */
void IsoCli::announceBatch(bool silent, std::size_t count, std::string_view item, std::string_view verb) {
	if (silent) {
		return;
	}
	verboseInfo(silent, {"Located ", std::to_string(count), " ", item, count == 1 ? "" : "s",
	                     "; Attempting to ", verb, "...\n"});
}

/**
 * @brief Run mount or unmount workers and combine input and worker failures into the exit status.
 *
 * After either operation, attempt to remove /mnt/ISOs if it is empty.
 */
int IsoCli::executeMountBatch(const ParsedArgs& args, const InputSet& paths, bool hasErrors,
	const char* emptyMessage) {
	if (paths.empty()) {
		if (GlobalState::g_operationCancelled.load()) {
			return 1;
		}
		// Unmount scans the mount directory even when no operands are supplied.
		const bool afterOutput = args.action == CliAction::Umount || !args.paths.empty() || args.depthWarning;
		verboseWarn(args.silentMode, emptyMessage, afterOutput);
		return hasErrors ? 1 : 0;
	}

	const bool mounting = args.action == CliAction::Mount;
	const auto operation = mounting ? "mount" : "umount";
	announceBatch(args.silentMode, paths.size(), mounting ? "ISO file" : "mount point",
		mounting ? "mount" : "unmount");
	ScopedVerboseResults batchResults;
	bool verbose = false;
	BatchProgress progress(ProgressMode::Cli, operation, paths.size(), 0, verbose, args.silentMode);
	runMountBatch(paths, mounting, args.silentMode, progress.results);
	progress.finish();

	std::error_code ec;
	fs::remove("/mnt/ISOs", ec);
	const auto counts = progress.results.snapshot();
	if (!args.silentMode && verbose) {
		printSummary(operation, counts);
	}
	return counts.failed || hasErrors ? 1 : 0;
}
