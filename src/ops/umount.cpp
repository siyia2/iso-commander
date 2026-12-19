// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file umount.cpp
 * @brief Filesystem unmounting and mount directory cleanup.
 */

module;

#include <libmount/libmount.h>

module isocmd.operations.umount;

import std;
import isocmd.operations.mountRecords;
import isocmd.platform.posix;
import isocmd.core.cancellation;
import isocmd.core.globalMutexes;
import isocmd.ui.display.display;
import isocmd.ui.display.themes;
import isocmd.ui.info.verbose;
import isocmd.util.stringManipulation;

namespace {

	/**
	 * @brief Formatter for unmount-specific verbose terminal messages.
	 * @details Generates ANSI color-coded strings for unmounting operations,
	 * utilizing std::string_view and buffer reservation to ensure high performance
	 * and minimal heap allocations during batch processing.
	 */
	struct VerboseMessageFormatter {
		const SemanticUIColors tc;

		/**
		 * @brief Resolve the colors used to format unmount results.
		 */
		VerboseMessageFormatter() : tc(resolveVerboseTheme()) {}

		// Change parameters to std::string_view to avoid caller-side allocations
		/**
		 * @brief Build the unmount result line for the supplied path and status.
		 */
		std::string format(std::string_view messageType, std::string_view path) const {

			std::string buf;
			// Pre-calculating a safe minimum size prevents multiple reallocations during append
			buf.reserve(128 + path.size());

			auto appendError = [&](std::string_view tag) {

				appendText(buf, {tc.error, "✗ ", tc.warning, path, tc.label, " {", tag, "}", tc.reset});
			};

			// Compare mount paths without allocating strings.
			if (messageType == "success") {
				appendText(buf, {tc.path, "✓ ", path, tc.reset});
			}
			else if (messageType == "root_error") appendError("needsRoot");
			else if (messageType == "error")      appendError("notAnISO");
			else if (messageType == "cancel")     appendError("cxl");

			return buf;

		}
	};

} // namespace

namespace fs = std::filesystem;

/**
 * @brief Checks if a directory is empty.
 * @details Used primarily to determine if a mount point can be safely removed
 * if a umount2 call fails but the directory contains no data.
 *
 * @param path The absolute path to the directory.
 * @return True if the directory exists and contains no entries, false otherwise.
 */
static bool isDirectoryEmpty(const std::string& path) {

	if (!std::filesystem::exists(path)) return false;

	return std::filesystem::directory_iterator(path) ==
		std::filesystem::directory_iterator();

}

/**
 * @brief Formats a mount point path for console output.
 * @details Breaks the path into segments using parseMountPointComponents.
 * Converts non-owning string_views into a styled, owning std::string based
 * on ANSI palette settings and user display configuration.
 *
 * @param isoDir The directory path to format.
 * @return A fully constructed, styled string ready for display.
 */
static std::string formatDirText(const std::string& isoDir) {

	auto dirParts = parseMountPointComponents(isoDir);

	std::string formattedDir{std::get<1>(dirParts)};
	std::string_view squareColor = UI::Palette::DimGray;

	if (displayConfig::toggleFullListUmount) {
		formattedDir = std::string(std::get<0>(dirParts))
		               + formattedDir
		               + std::string(squareColor)
		               + std::string(std::get<2>(dirParts))
		               + std::string(UI::Palette::BoldReset);
	}

	return formattedDir;

}

/**
 * @brief Formats a mount-point path with the selected verbose message template.
 *
 * @param isoDir Directory path to display.
 * @param fmt Verbose message formatter.
 * @param messageKey Key of the message template.
 * @return Styled verbose message.
 */
static std::string formatDirForDisplay(const std::string& isoDir, VerboseMessageFormatter& fmt, const char* messageKey) {

	return fmt.format(messageKey, formatDirText(isoDir));

}

/**
 * @brief Attempts to unmount one ISO and remove its mount point directory.
 * @return True on successful unmount or if the directory is already empty.
 */
static bool tryUnmountISO(const std::string& isoDir) {

	// Allocate an isolated libmount context for this mount point.
	libmnt_context* ctx = mnt_new_context();
	if (!ctx) return false;

	mnt_context_set_target(ctx, isoDir.c_str());
	mnt_context_enable_lazy(ctx, 1);    // Matches MNT_DETACH
	mnt_context_enable_loopdel(ctx, 1); // Cleans up /dev/loopX

	const int result = mnt_context_umount(ctx);
	mnt_free_context(ctx);

	if (result == 0 || isDirectoryEmpty(isoDir)) {
		posix::rmdir(isoDir.c_str());
		return true;
	}
	return false;

}

/**
 * @brief Performs unmount operations on a list of ISO mount points.
 *
 * Each mount point uses an isolated libmount context, lazy detach and
 * automatic loop device cleanup. Verbose records are published in batches.
 *
 * @param isoDirs        Vector of mount point directories to unmount.
 * @param completedTasks Atomic counter incremented for each successful unmount.
 * @param failedTasks    Atomic counter incremented for each failure
 *                       (including cancellation and context allocation failure).
 * @param silentMode     Suppresses all message generation; only counters are updated.
 * @param cancelledTasks Optional counter incremented for each cancelled unmount.
 *
 * @warning Requires root (geteuid() == 0). Without it every entry gets "root_error".
 */
void unmountISO(
	const std::vector<std::string>& isoDirs,
	std::atomic<std::size_t>* completedTasks,
	std::atomic<std::size_t>* failedTasks,
	bool silentMode,
	std::atomic<std::size_t>* cancelledTasks)
{

	const bool hasRoot = (posix::geteuid() == 0);
	// Results are kept as compact records (directory + message key) and turned into
	// lines only when they are printed; see forEachUmountLine().
	std::vector<UmountRecord> tempRecords;
	constexpr std::size_t kBatchSize = 50;
	if (!silentMode) tempRecords.reserve(kBatchSize);
	auto flushTemporaryBuffers = [&]() {

		if (silentMode || tempRecords.empty()) return;
		std::lock_guard<std::mutex> lock(GlobalMutexes::resultSetsMutex);
		verboseSets.umountRecords.insert(verboseSets.umountRecords.end(),
			std::make_move_iterator(tempRecords.begin()),
			std::make_move_iterator(tempRecords.end()));
		tempRecords.clear();

	};
	auto record = [&](const std::string& isoDir, const char* messageKey, bool completed) {

		if (!silentMode) tempRecords.push_back({isoDir, messageKey, completed});

	};
	auto maybeFlush = [&]() {

		if (!silentMode && tempRecords.size() >= kBatchSize) flushTemporaryBuffers();

	};

	if (!hasRoot) {
		if (!silentMode) {
			for (const auto& isoDir : isoDirs) record(isoDir, "root_error", false);
			flushTemporaryBuffers();
		}
		failedTasks->fetch_add(isoDirs.size(), std::memory_order_relaxed);
		return;
	}
	for (const auto& isoDir : isoDirs) {
		if (GlobalState::g_operationCancelled.load(std::memory_order_relaxed)) {
			record(isoDir, "cancel", false);
			if (cancelledTasks) cancelledTasks->fetch_add(1, std::memory_order_relaxed);
			failedTasks->fetch_add(1, std::memory_order_relaxed);
			maybeFlush();
			continue;
		}

		if (tryUnmountISO(isoDir)) {
			completedTasks->fetch_add(1, std::memory_order_relaxed);
			record(isoDir, "success", true);
		} else {
			failedTasks->fetch_add(1, std::memory_order_relaxed);
			record(isoDir, "error", false);
		}
		maybeFlush();
	}
	flushTemporaryBuffers();

}

// ---------------------------------------------------------------------------
// Unmount results: records are turned into lines only when printed.
// ---------------------------------------------------------------------------
/**
 * @brief Emit sorted unmount messages for the selected outcome.
 */
void forEachUmountLine(bool completed, const std::function<void(std::string_view)>& fn) {

	VerboseMessageFormatter formatter;
	mount_records::emitSorted(
		verboseSets.umountRecords, [completed](const UmountRecord& r) { return r.completed == completed; },
		[](const UmountRecord& r) { return formatDirText(r.mountPoint); },
		[&](const UmountRecord& r) { return formatDirForDisplay(r.mountPoint, formatter, r.messageKey); },
		fn);

}
