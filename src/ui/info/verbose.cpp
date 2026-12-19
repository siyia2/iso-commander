// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file verbose.cpp
 * @brief Detailed operation outcomes and interactive search reports.
 */

module isocmd.ui.info.verbose;

import std;
import isocmd.ui.display.display;
import isocmd.util.stringManipulation;
import isocmd.operations.umount;
import isocmd.operations.mount;
import isocmd.operations.mountRecords;
import isocmd.platform.posix;
import isocmd.input.lineEditor.lineEditor;
import isocmd.core.cancellation;
import isocmd.database.refreshReport;
import isocmd.input.terminalControl;
import isocmd.ui.interface.pausePrompts;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.display.themes;

VerboseResultStore verboseResults;

/** @brief Flush all worker messages when one category reaches its threshold. */
void BatchReporter::addSuccess(std::string message) {

	completed.push_back(std::move(message));
	if (completed.size() >= limit) flush();

}

/** @brief Buffer a failed transfer for batched publication. */
void BatchReporter::addError(std::string message) {

	failed.push_back(std::move(message));
	if (failed.size() >= limit) flush();

}

/** @brief Move the worker's strings into their deduplicated output sets. */
void BatchReporter::flush() {

	if (completed.empty() && failed.empty() && skipped.empty()) return;
	std::lock_guard lock(mutex);
	auto publish = [](auto& local, auto& shared) {
		shared.insert(std::make_move_iterator(local.begin()), std::make_move_iterator(local.end()));
		local.clear();
	};
	publish(completed, successes);
	publish(failed, errors);
	if (!skipped.empty()) publish(skipped, skips);

}

/**
 * @brief Construct the source label for a transfer result using the active display mode.
 */
std::string buildDisplaySrc(std::string_view srcDir, std::string_view srcFile) {

	if (!displayConfig::toggleNamesOnly) {
		std::string s;
		s.reserve(srcDir.size() + srcFile.size() + 1);
		appendText(s, {srcDir, "/", srcFile});
		return s;
	}
	return std::string(srcFile);

}

/**
 * @brief Clear operation messages and release stored mount and unmount records.
 */
void VerboseResultStore::clear() {

	sets_.operationCompleted.clear();
	sets_.operationFailed.clear();
	sets_.operationSkipped.clear();
	sets_.uniqueErrorTokenMessages.clear();
	std::vector<MountRecord>().swap(sets_.mountRecords); // also release capacity
	std::vector<UmountRecord>().swap(sets_.umountRecords);

}

void clearGlobalVerboseSets() { verboseResults.clear(); }

/**
 * @brief Return the steady-clock timestamp in nanoseconds for measuring durations.
 */
std::int64_t monotonicNowNs() {

	return std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();

}

/**
 * @brief Inserts the fixed-color operation label after a result's status symbol.
 *
 * Keeps the original status and body colors, including diagnostics on continuation
 * lines. Input-validation errors without a status receive a failure symbol.
 * Formatting is deferred until display so stored messages and their ordering
 * remain unchanged. All status markers are followed by a space.
 */
std::string formatVerboseLine(std::string_view operation, std::string_view line) {

	if (line.empty()) return {};

	// Result producers prefix their text with theme SGR sequences.
	std::size_t offset = 0;
	while (line.substr(offset).starts_with("\033[")) {
		const auto end = line.find('m', offset + 2);
		if (end == std::string_view::npos) break;
		offset = end + 1;
	}

	const auto theme = resolveVerboseTheme();
	const auto operationColor = getOperationColor(operation);
	std::string result;
	result.reserve(line.size() + operationColor.size() + operation.size() +
		theme.label.size() + offset + 8);

	const auto body = line.substr(offset);
	for (std::string_view status : {"✓ ", "– ", "✗ "}) {
		if (!body.starts_with(status)) continue;
		result.append(line.substr(0, offset + status.size()))
			.append(operationColor).append(operation)
			.append(theme.label).append(": ")
			.append(offset ? line.substr(0, offset) : theme.reset)
			.append(body.substr(status.size()));
		return result;
	}

	// Token and destination validation messages have no preexisting status.
	appendText(result, {theme.error, "✗ ", operationColor, operation, theme.label, ": ", theme.error, line});
	if (!offset) result.append(theme.reset);
	return result;

}

/**
 * @brief Start each group lazily, so compact mount records need no preliminary
 * count pass. Preserve the strings-before-records order within a group.
 */
void verbosePrint(std::string_view operation, VerboseLayout layout) {
	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	pressEnterToContinueWithRepaint([&] {
		const auto vt = getVerboseTheme();
		SyncOutput sync;
		clearScrollBuffer();
		std::cout << "\n";

		const bool mount = layout == VerboseLayout::Mount;
		bool printed = false;
		auto group = [&](const auto& messages, std::optional<MountRecKind> kind, bool error = false) {
			bool first = true;
			auto emit = [&](std::string_view message) {
				if (first && printed)
					std::cout << "\n";
				first = false;
				printed = true;
				const auto line = formatVerboseLine(operation, message);
				if (error)
					std::cerr << vt.red << line << vt.reset << "\n";
				else
					std::cout << line << "\n";

			};

			std::vector<std::string_view> views(messages.begin(), messages.end());
			std::sort(views.begin(), views.end(),
				[](auto a, auto b) { return mount_records::compareIgnoreCase(a, b) < 0; });
			for (auto item : views)
				emit(item);
			if (!kind) return;
			if (mount)
				forEachMountLine(*kind, emit);
			else if (layout == VerboseLayout::Basic)
				forEachUmountLine(*kind == MountRecKind::Completed, emit);
		};
		group(verboseResults.view().operationCompleted, MountRecKind::Completed);
		if (layout != VerboseLayout::Basic)
			group(verboseResults.view().operationSkipped, MountRecKind::Skipped);
		group(verboseResults.view().operationFailed, MountRecKind::Failed, mount);
		group(verboseResults.view().uniqueErrorTokenMessages, std::nullopt, mount);
	});
}

/**
 * @brief Prints and clears any unique error messages from tokenization.
 *
 * Used to surface verbose input errors produced by dry-runs (cp/mv/rm).
 */
void displayErrors() {

	auto& errors = verboseResults.view().uniqueErrorTokenMessages;
	if (errors.empty()) return;
	std::cout << "\n";
	for (const auto& error : errors) std::cout << error << "\n";
	verboseResults.clearInputErrors();

}

/**
 * @brief Checks whether the result store contains error tokens with no other
 *        operation outcomes or mount/unmount records.
 *
 * @return true if uniqueErrorTokenMessages is non-empty and
 *         operationFailed, operationSkipped, operationCompleted,
 *         mountRecords, and umountRecords are all empty; false otherwise.
 */
static bool hasNoValidInput() {

	return !verboseResults.view().uniqueErrorTokenMessages.empty() &&
		verboseResults.view().operationFailed.empty() &&
		verboseResults.view().operationSkipped.empty() &&
		verboseResults.view().operationCompleted.empty() &&
		verboseResults.view().mountRecords.empty() &&
		verboseResults.view().umountRecords.empty();

}

/**
 * @brief Clears the scroll buffer, prints the "No valid input provided."
 *        notice, and waits for the user to press Enter before repainting.
 */
static void renderNoValidInputNotice() {

	const auto c = getVerboseTheme();

	pressEnterToReturnWithRepaint([&] {
		SyncOutput sync;
		clearScrollBuffer();
		std::cout << "\n" << c.red << "No valid input provided." << UI::Palette::BoldReset << "\n";
	});

}

/**
 * @brief Determines whether line-editor history should be cleared after a
 *        destructive operation on filtered results.
 *
 * @param operation       Action string ("mv", "rm", "umount", ...).
 * @param isFiltered      Whether a search filter is active.
 * @param resetFilterAfterOperation Whether a destructive operation occurred prior to this
 *                        results pass.
 * @return true if operation is "mv", "rm", or "umount" and both isFiltered
 *         and resetFilterAfterOperation are true; false otherwise.
 */
static bool shouldClearLineEditorHistory(const std::string& operation,
	bool isFiltered,
	bool resetFilterAfterOperation) {

	constexpr std::string_view destructive[] = {"mv", "rm", "umount"};
	return isFiltered && resetFilterAfterOperation && std::ranges::contains(destructive, operation);

}

/**
 * @brief Reports the results of an ISO file-selection operation.
 *
 * Examines the result store: prints a "no valid input" notice, or delegates to
 * verbosePrint when @p verbose is set.
 *
 * - **"No valid input" check:** if uniqueErrorTokenMessages is non-empty and
 *   operationFailed, operationSkipped, operationCompleted, mountRecords, and
 *   umountRecords are all empty, clears the scroll buffer, prints the notice,
 *   and waits for Enter.
 * - **Verbose output:** if @p verbose is true, clears the scroll buffer and
 *   calls verbosePrint. The mount layout includes the skipped group.
 * - **History clear:** after a destructive operation (mv, rm, umount), if
 *   @p isFiltered and @p resetFilterAfterOperation are both true, line-editor history is
 *   cleared so stale indices cannot be re-run.
 *
 * @param operation       Action string ("mount", "mv", "rm", "umount", ...);
 *                        drives the verbosePrint layout mode and the
 *                        history-clear gate.
 * @param verbose         If true, triggers the detailed results screen.
 * @param isFiltered      Whether a search filter is active; gates the
 *                        history-clear path with @p resetFilterAfterOperation.
 * @param resetFilterAfterOperation True after a destructive operation; triggers the
 *                        history clear on the next results pass.
 */
void handleSelectIsoFilesResults(const std::string& operation, bool& verbose,
	bool& isFiltered, bool& resetFilterAfterOperation) {

	if (hasNoValidInput()) {
		renderNoValidInputNotice();
	} else if (verbose) {
		clearScrollBuffer();
		verbosePrint(operation, operation == "mount" ? VerboseLayout::Mount : VerboseLayout::Basic);
	}

	if (shouldClearLineEditorHistory(operation, isFiltered, resetFilterAfterOperation)) {
		editorClearHistory();
	}

}

namespace {

	/** @brief Format the same path diagnostics for image and ISO searches. */
	void appendInvalidPaths(std::string& output, const std::unordered_set<std::string>& paths,
		const VerboseAndDatabaseTheme& vt) {

		appendText(output, {color, "Invalid paths omitted from search: ", vt.red});
		for (auto it = paths.begin(); it != paths.end(); ++it) {
			if (it != paths.begin()) output += ' ';
			appendText(output, {"'", *it, "'"});
		}
		output += color;

	}

	/**
	 * @brief Prints deduplicated system-level I/O error messages.
	 *
	 * @param uniqueErrorMessages Deduplicated system-level I/O errors encountered during scanning.
	 */
	void printUniqueErrorMessages(const std::unordered_set<std::string>& uniqueErrorMessages) {

		if (uniqueErrorMessages.empty()) return;

		for (const auto& error : uniqueErrorMessages) {
			std::cout << error;
		}
		std::cout << "\n";

	}

	/**
	 * @brief Evaluates state and prints the color-coded outcome of the database refresh.
	 *
	 * Evaluates the outcome across the mutually exclusive status branches (Cancelled,
	 * database access failure, lack of valid paths, no new ISO found, no ISO found,
	 * or successful import with delta count).
	 *
	 * @param report Final database refresh counters and outcome flags.
	 * @param vt Colors for the report.
	 */
	void printDatabaseRefreshOutcome(const DatabaseRefreshReport& report,
		const VerboseAndDatabaseTheme& vt, bool cancelled) {
		if (cancelled) {
			std::cout << "\n" << vt.green << "Database Refresh: [" << vt.yellow << "Cancelled" << vt.green << "]" << vt.bold << "\n";
		} else if (report.hasIsoFiles && report.newISOFound && !report.saveSuccess) {
			std::cout << "\n" << vt.red << "Database Refresh failed: [" << vt.yellow << "Unable to access the database file" << vt.red << "]" << vt.bold << "\n";
		} else if (!report.hasValidPaths) {
			std::cout << "\n" << vt.red << "Database refresh failed: [" << vt.yellow << "Lack of valid paths" << vt.red << "]" << vt.bold << "\n";
		} else if (report.hasIsoFiles && !report.newISOFound && !report.saveSuccess) {
			std::cout << "\n" << vt.green << "Database Refresh: [" << vt.yellow << "No new ISO found" << vt.green << "]" << vt.bold << "\n";
		} else if (!report.hasIsoFiles) {
			std::cout << "\n" << vt.green << "Database Refresh: [" << vt.yellow << "No ISO found" << vt.green << "]" << vt.bold << "\n";
		} else if (report.hasIsoFiles && report.saveSuccess && report.newISOFound) {
			std::cout << "\n" << vt.green << "Database Refresh: [" << vt.magenta << report.deltaCount << " ISO imported" << vt.green << "]" << vt.bold << "\n";
		}

	}

	/** @brief Show the zero total only for an all-invalid search with no processed files. */
	void printScanTotals(const DatabaseRefreshReport& report, const VerboseAndDatabaseTheme& vt) {

		if (report.hasValidPaths)
			std::cout << "\r" << color << "Total files processed: " << report.totalProcessed << "\n";
		if (report.invalidPaths.empty()) return;
		if (!report.totalProcessed && !report.hasValidPaths)
			std::cout << "\r" << color << "Total files processed: 0\n" << std::flush;
		std::string paths("\n");
		appendInvalidPaths(paths, report.invalidPaths, vt);
		std::cout << paths << "\n";

	}

	/**
	 * @brief Renders the complete final results screen block.
	 *
	 * Handles screen clearing, buffer management, header repainting on resize,
	 * processing metrics, error/invalid path reporting, and status outcome printing.
	 *
	 * @param report              Snapshot of all values needed to render the
	 *                            database refresh report (see struct docs).
	 * @param vt                  Theme structure providing color codes.
	 * @param repaintCallerHeader Optional callback to reprint caller screen header on resize.
	 */
	void renderDatabaseRefreshReport(const DatabaseRefreshReport& report,
		const VerboseAndDatabaseTheme& vt, bool cancelled,
		const std::function<void()>& repaintCallerHeader = {}) {

		SyncOutput sync;
		clearScrollBuffer();

		if (repaintCallerHeader) repaintCallerHeader();
		std::cout << "\n";
		printScanTotals(report, vt);
		printUniqueErrorMessages(report.uniqueErrorMessages);

		std::cout << color << "\nTime Elapsed: " << std::fixed << std::setprecision(1)
		          << report.totalElapsed << "s\n";

		printDatabaseRefreshOutcome(report, vt, cancelled);

	}

} // namespace

/**
 * @brief Render the completed import statistics and any path errors.
 */
void displayDatabaseRefreshReport(const DatabaseRefreshReport& report,
	const VerboseAndDatabaseTheme& vt,
	const std::function<void()>& repaintCallerHeader) {

	pressEnterToContinueWithRepaint([&] {
		renderDatabaseRefreshReport(report, vt, GlobalState::g_operationCancelled.load(), repaintCallerHeader);
	});

}

/**
 * @brief Consume the search diagnostics once and retain their text for resize replay.
 */
static std::string formatSearchDiagnostics(ImageSearchReportContext& req,
	const VerboseAndDatabaseTheme& vt) {
	std::string output("\n");
	const auto& invalid = req.invalidDirectoryPaths;
	if (req.directoryPaths.empty() && !invalid.empty()) {
		appendText(output, {"\r", color, "Total files processed: 0"});
	}
	if (!invalid.empty()) {
		output += "\n\n";
		appendInvalidPaths(output, invalid, vt);
	}
	for (auto it = req.searchErrors.begin(); it != req.searchErrors.end(); ++it) {
		output += it == req.searchErrors.begin() ? "\n\n" : "\n";
		output += *it;
	}
	req.searchErrors.clear();
	req.invalidDirectoryPaths.clear();
	if (!req.directoryPaths.empty() && output.starts_with("\n\n\n")) output.erase(0, 1);
	return output;
}

/**
 * @brief Writes color-coded file discovery and cache summary blocks to `std::cout`.
 *
 * Does nothing when cancellation has been requested via `GlobalState::g_operationCancelled`.
 *
 * @param req            Search results and cache counts to format.
 * @param vt             Theme color and style tokens.
 * @param hasFindContent Whether the diagnostics contain more than the initial newline.
 */
static void printDiscoveryStatusBlocks(const ImageSearchReportContext& req,
	const VerboseAndDatabaseTheme& vt,
	const bool hasFindContent) {

	if (GlobalState::g_operationCancelled.load()) return;

	const char* const sectionPrefix = hasFindContent ? "\n\n" : "\n";

	if (!req.discoveredImagePaths.empty()) {
		std::cout << sectionPrefix
		          << vt.green << req.discoveredImagePaths.size() << " "
		          << vt.orange << "{" << req.fileExtension << "} "
		          << vt.green << "files found" << vt.yellow << "\n"
		          << req.previousCacheSize << " "
		          << vt.orange << "{" << req.fileExtension << "} "
		          << vt.yellow << "cached entries" << vt.reset << vt.bold << "\n\n";
	}

	if (!req.newFilesFound && !req.files.empty() && !req.list) {
		std::cout << sectionPrefix
		          << vt.red << "0 "
		          << vt.orange << "{" << req.fileExtension << "} "
		          << vt.red << "files found " << vt.yellow << "\n"
		          << req.files.size() << " "
		          << vt.orange << "{" << req.fileExtension << "} "
		          << vt.yellow << "cached entries | "
		          << vt.blue << "ls "
		          << vt.yellow << "↵ to list" << vt.reset << vt.bold << "\n\n";
	}

	if (req.files.empty() && !req.list) {
		std::cout << sectionPrefix
		          << vt.red << "0" << vt.orange << " {" << req.fileExtension << "} "
		          << vt.red << "files found\n"
		          << vt.yellow << "0" << vt.orange << " {" << req.fileExtension << "} "
		          << vt.yellow << "cached entries\n"
		          << vt.reset << vt.bold << "\n";
	}

}

/**
 * @brief Snapshot the search results once and replay the summary on resize.
 */
void verboseImageSearchResults(ImageSearchReportContext& req,
	const std::function<void()>& repaintCallerHeader) {

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	const auto vt = getVerboseTheme();
	const bool hadDirectories = !req.directoryPaths.empty();
	const auto diagnostics = formatSearchDiagnostics(req, vt);
	const auto totalProcessed = req.totalFiles.load();
	const double elapsed = static_cast<double>(monotonicNowNs() - req.start_time_ns) / 1e9;

	pressEnterToContinueWithRepaint([&] {
		SyncOutput sync;
		clearScrollBuffer();
		if (repaintCallerHeader) repaintCallerHeader();
		if (hadDirectories) {
			std::cout << "\n\r" << color << "Total files processed: " << totalProcessed << vt.reset;
		}
		std::cout << diagnostics;
		printDiscoveryStatusBlocks(req, vt, diagnostics.size() > 1);
		std::cout << color << "Time Elapsed: " << std::fixed << std::setprecision(1)
		          << elapsed << "s" << vt.bold << "\n";
	});
	clearScrollBuffer();
}
