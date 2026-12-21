// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cmdExecution.cpp
 * @brief Command-line input collection, batch execution and result reporting.
 *
 * Mount and unmount workers claim paths from a sorted list. After cancellation,
 * remaining paths are accounted for once the workers finish.
 */

module isocmd.cli.cmdAutomation;

import std;
import isocmd.util.directoryScan;
import isocmd.util.stringManipulation;
import isocmd.ui.bar.progressBar;
import isocmd.ops.mountRecords;
import isocmd.ui.info.verbose;
import isocmd.ui.cli.syncOutput;
import isocmd.ops.opResults;
import isocmd.threadpool.workerGroup;
import isocmd.infra.cancellation;
import isocmd.infra.threadCaps;
import isocmd.input.terminalControl;
import isocmd.ops.mount;
import isocmd.ops.umount;
import isocmd.threadpool.threadpool;
import isocmd.ui.display.themes;

namespace fs = std::filesystem;

using namespace IsoCli;

// ─── Palette helpers ─────────────────────────────────────────────────────────

/**
 * @brief Print a bold/reset-coloured informational line to stdout.
 *        Unless silentMode is set, print BoldReset and a newline before the message.
 */
void IsoCli::verboseInfo(bool silentMode, const std::string& msg) {

	if (silentMode) return;
	std::cout << UI::Palette::BoldReset << "\n" << msg;
}

/**
 * @brief Print a themed warning notice to stdout and append a blank line.
 *        Gated by silentMode.
 */
void IsoCli::verboseWarn(bool silentMode, const std::string& msg) {

	const PrintListTheme c = getListColors();
	if (silentMode) return;
	std::cout << c.num << "\n\n" << msg << UI::Palette::Reset << "\n\n";
}

/**
 * @brief Emit a coloured warning to stderr, gated by silentMode.
 *
 * Prints the optional path in the list theme’s index colour, followed by the reason.
 * Pass an empty @p path to omit the quoted-path segment entirely.
 * Adds a terminating period if the reason does not already have one.
 */
void IsoCli::warnMsg(bool silentMode, std::string_view reason, std::string_view path) {

	const PrintListTheme c = getListColors();
	if (silentMode) return;
	std::cerr << c.num << "\n" << "Warning: ";
	if (!path.empty())
		std::cerr << "'" << c.indexA << path << c.num << "' ";
	std::cerr << reason;
	if (!reason.empty() && reason.back() != '.')
		std::cerr << '.';
	std::cerr << UI::Palette::Reset;
}

/**
 * @brief Emit a coloured error to stderr.
 *        Always shown regardless of silentMode.
 */
void IsoCli::errMsg(std::string_view msg) {

	const PrintListTheme c = getListColors();
	std::cerr << c.indexA << "\n" << "Error: " << msg << UI::Palette::Reset << "\n\n";
}

void IsoCli::warnPathError(const ParsedArgs& args, const std::string& raw, const fs::path& path,
	const char* operation, std::error_code ec) {
	const fs::filesystem_error error(operation, path, ec);
	warnMsg(args.silentMode, std::string("Error processing path: ") + error.what(), raw);
}

/**
 * @brief Recursion skips symlinks. Explicit input paths still follow them.
 */
static void scanDirectory(const fs::path& dir, const ParsedArgs& args, int depth, InputSet& files,
	bool& hasErrors, bool (*accept)(const fs::path&)) {
	directory_scan::Directory scan(dir);
	for (; scan; scan.advance()) {
		if (GlobalState::g_operationCancelled.load()) return;
		const auto& path = scan.entry().path();
		if (scan.symlink()) continue;
		if (scan.regularFile()) {
			if (accept(path)) scan.insertCanonical(files);
		} else if (scan.directory() && (args.maxDepth == -1 || depth < args.maxDepth)) {
			scanDirectory(path, args, depth + 1, files, hasErrors, accept);
		}
	}
	if (scan.error) {
		warnMsg(args.silentMode, std::string("Error scanning directory: ") + scan.error->what(), dir.string());
		hasErrors = true;
	}
}

static void announceScan(const fs::path& path, const ParsedArgs& args) {
	const std::string depth =
		args.maxDepth == 0
		? "surface scan"
		: "max depth: " + (args.maxDepth < 0 ? "unlimited" : std::to_string(args.maxDepth));
	verboseInfo(args.silentMode, "Scanning directory " + path.string() + " (" + depth + ")...");
}

/**
 * @brief Collect distinct eligible input paths and report invalid operands separately.
 */
bool IsoCli::collectInputs(const ParsedArgs& args, InputSet& files, bool& hasErrors,
	bool (*accept)(const fs::path&), std::string_view invalid, bool* noScanDir) {

	std::unordered_set<std::string_view> seen;
	for (const auto& raw : args.paths) {
		if (GlobalState::g_operationCancelled.load()) {
			verboseWarn(args.silentMode, "Operation cancelled by user.");
			return true;
		}
		if (!seen.insert(raw).second) continue;
		fs::path path(raw);
		std::error_code ec;
		const auto status = fs::status(path, ec);
		if (!fs::status_known(status)) {
			warnPathError(args, raw, path, "status", ec);
		} else if (!fs::exists(status)) {
			warnMsg(args.silentMode, "does not exist, skipping.", raw);
		} else if (fs::is_regular_file(status)) {
			if (accept(path)) {
				const auto canonical = fs::canonical(path, ec);
				if (!ec) {
					files.insert(canonical.string());
					continue;
				}
				warnPathError(args, raw, path, "cannot make canonical path", ec);
			} else warnMsg(args.silentMode, invalid, raw);
		} else if (fs::is_directory(status)) {
			disableInput();
			announceScan(path, args);
			scanDirectory(path, args, 0, files, hasErrors, accept);
			if (noScanDir)
				*noScanDir = false;
			continue;
		} else {
			warnMsg(args.silentMode, "is not a valid file or directory, skipping.", raw);
		}
		hasErrors = true;
	}
	return false;

}

/**
 * @brief Schedule sorted mount or unmount requests and account for unclaimed paths on cancellation.
 */
static void runMountBatch(const InputSet& inputs, bool mounting, bool silent, OperationBatchResults& r) {

	std::vector<std::string> paths(inputs.begin(), inputs.end());
	std::sort(paths.begin(), paths.end());
	auto process = [&](const std::vector<std::string>& batch) {
		if (mounting)
			mountIsoFiles(batch, &r.completedTasks, &r.failedTasks, &r.skippedTasks, silent,
				&r.cancelledTasks);
		else
			unmountISO(batch, &r.completedTasks, &r.failedTasks, silent, &r.cancelledTasks);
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
				if (i >= paths.size()) break;
				process({paths[i]});
				r.completedBytes.fetch_add(1);
			}
		});
	}
	jobs.wait();
	// The backend records unclaimed paths as cancelled after workers drain.
	const auto first = next.load();
	if (GlobalState::g_operationCancelled.load() && first < paths.size())
		process(std::vector<std::string>(paths.begin() + first, paths.end()));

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
	auto group = [&](const auto& messages, MountRecKind kind) {
		bool first = true;
		auto emit = [&](std::string_view line) {
			if (first && printedGroup)
				std::cout << "\n";
			first = false;
			printedGroup = true;
			std::cout << formatVerboseLine(operation, line) << UI::Palette::BoldReset << "\n";
		};
		for (const auto& line : messages)
			emit(line);
		if (operation == "mount")
			forEachMountLine(kind, emit);
		if (unmount)
			forEachUmountLine(kind == MountRecKind::Completed, emit);
	};
	group(verboseResults.view().operationCompleted, MountRecKind::Completed);
	if (!unmount)
		group(verboseResults.view().operationSkipped, MountRecKind::Skipped);
	group(verboseResults.view().operationFailed, MountRecKind::Failed);

	const auto title = unmount ? "Unmount" : operation == "mount" ? "Mount" : "Conversion";
	std::cout << "\n" << title << " summary:\n Successful: " << counts.successful << "\n";
	if (!unmount)
		std::cout << " Skipped:    " << counts.skipped << "\n";
	std::cout << " Failed:     " << counts.failed << UI::Palette::Reset << "\n\n";
}

void IsoCli::announceBatch(bool silent, std::size_t count, std::string_view item, std::string_view verb) {
	if (silent) return;
	std::string message;
	appendText(message, {"Located ", std::to_string(count), " ", item, count == 1 ? "" : "s",
	                     "; Attempting to ", verb, "...\n"});
	verboseInfo(silent, message);
}

int IsoCli::executeMountBatch(const ParsedArgs& args, const InputSet& paths, bool hasErrors,
	const char* emptyMessage) {
	if (paths.empty()) {
		if (GlobalState::g_operationCancelled.load()) return 1;
		verboseWarn(args.silentMode, emptyMessage);
		return hasErrors ? 1 : 0;
	}

	const bool mounting = args.action == CliAction::Mount;
	const auto operation = mounting ? "mount" : "umount";
	announceBatch(args.silentMode, paths.size(), mounting ? "ISO file" : "mount point",
		mounting ? "mount" : "unmount");
	bool verbose = false;
	BatchProgress progress(ProgressMode::Cli, operation, paths.size(), 0, verbose, args.silentMode);
	runMountBatch(paths, mounting, args.silentMode, progress.results);
	progress.finish();

	if (!mounting) {
		std::error_code ec;
		fs::remove("/mnt/ISOs", ec);
	}
	const auto counts = progress.results.snapshot();
	if (!args.silentMode && verbose) printSummary(operation, counts);
	return counts.failed || hasErrors ? 1 : 0;
}
