// SPDX-License-Identifier: GPL-3.0-or-later

module;

#include <libmount/libmount.h>

module isocmd.ops.umount;

import std;
import isocmd.ops.mountRecords;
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

		VerboseMessageFormatter() : tc(resolveVerboseTheme()) {}

		// Change parameters to std::string_view to avoid caller-side allocations
		std::string format(std::string_view messageType, std::string_view path) const {

			std::string buf;
			// Pre-calculating a safe minimum size prevents multiple reallocations during append
			buf.reserve(128 + path.size());

			auto appendError = [&](std::string_view tag) {

				buf.append(tc.error).append("✗ ")
				   .append(tc.warning).append(path)
				   .append(tc.label).append("  {").append(tag).append("}")
				   .append(tc.reset);

			};

			// Compare mount paths without allocating strings.
			if (messageType == "success") {
				buf.append(tc.path).append("✓ ").append(path)
				   .append(tc.reset);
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

	if (!std::filesystem::exists(path)) {
		return false;
	}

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
namespace {

	/// Case-insensitive three-way compare, the same ordering verbosePrint() uses.
	int compareMountPointIgnoreCase(std::string_view a, std::string_view b) {

		const std::size_t n = std::min(a.size(), b.size());
		for (std::size_t i = 0; i < n; ++i) {
			const int x = std::tolower(static_cast<unsigned char>(a[i]));
			const int y = std::tolower(static_cast<unsigned char>(b[i]));
			if (x != y) return x < y ? -1 : 1;
		}
		if (a.size() == b.size()) return 0;
		return a.size() < b.size() ? -1 : 1;

	}

	struct UmountLineRef {
		std::string key;   // displayed directory text
		std::size_t      index; // position in verboseSets.umountRecords
	};

} // namespace

std::size_t countUmountRecords(bool completed) {

	return static_cast<std::size_t>(std::count_if(
	    verboseSets.umountRecords.begin(), verboseSets.umountRecords.end(),
	    [completed](const UmountRecord& r) { return r.completed == completed; }));

}

void forEachUmountLine(bool completed, const std::function<void(std::string_view)>& fn) {

	const std::vector<UmountRecord>& records = verboseSets.umountRecords;
	VerboseMessageFormatter formatter;

	std::vector<UmountLineRef> refs;
	for (std::size_t i = 0; i < records.size(); ++i)
	    if (records[i].completed == completed)
	        refs.push_back({formatDirText(records[i].mountPoint), i});
	if (refs.empty()) return;

	auto line = [&](std::size_t i) {

		return formatDirForDisplay(records[i].mountPoint, formatter, records[i].messageKey);

	};

	// Ties (same directory text, e.g. different failure tags) are broken by the full
	// line, so repeated lines end up next to each other and can be dropped, as the
	// old string sets did.
	std::sort(refs.begin(), refs.end(), [&](const UmountLineRef& a, const UmountLineRef& b) {

		if (int c = compareMountPointIgnoreCase(a.key, b.key)) return c < 0;
		if (a.index == b.index) return false;
		const std::string la = line(a.index);
		const std::string lb = line(b.index);
		if (int c = compareMountPointIgnoreCase(la, lb)) return c < 0;
		return la < lb;

	});

	std::string previous;
	bool havePrevious = false;
	for (const UmountLineRef& ref : refs) {
		std::string current = line(ref.index);
		if (havePrevious && current == previous) continue;
		fn(current);
		previous = std::move(current);
		havePrevious = true;
	}

}
