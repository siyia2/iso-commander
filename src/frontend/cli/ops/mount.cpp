// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mount.cpp
 * @brief Command-line ISO discovery and mount requests.
 */

module isocmd.frontend.cli.automation;

import std;
import isocmd.backend.platform.posix;
import isocmd.backend.infra.cancellation;
namespace fs = std::filesystem;

using namespace IsoCli;

/**
 * @brief Check the filename extension for an ISO image without regard to case.
 */
static bool acceptsIso(const fs::path& path) {
	auto ext = path.extension().string();
	for (char& ch : ext) {
		ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	}
	return ext == ".iso";
}

/**
 * @brief Mounts ISO files supplied as command-line arguments.
 *
 * Validates provided paths, recursively scans directories according
 * to configured maximum depth limits, and collects unique ISO files.
 * Files are sorted for deterministic task ordering.
 *
 * Mounting is performed concurrently using the static thread pool,
 * respecting GlobalThreadCaps::MOUNT_THREAD_CAP and pool bounds.
 * Workers dynamically claim tasks from a shared atomic index and mount
 * one ISO at a time.
 *
 * Progress is shown through the progress-bar interface unless silent
 * mode is enabled. Mount operations have no byte-level progress, so the
 * bar is task-based: both "total" and "completed" counters are expressed
 * in number of ISO files. Detailed results and the operation summary
 * are displayed only when requested through the progress prompt.
 *
 * - @p args Parsed command-line arguments, including input paths,
 *             maximum scan depth, and silent-mode settings.
 *
 * @return 0 if every ISO mounted successfully (or there was nothing to
 *         mount and no path errors occurred);
 *         1 if any mount failed, a path-validation error occurred,
 *         root privileges were missing, or the operation was cancelled.
 */
int handleMount(const ParsedArgs& args) {
	if (posix::geteuid() != 0) {
		errMsg("Root privileges required for mounting ISOs.");
		return 1;
	}

	bool noScanDir = true;
	std::unordered_set<std::string> isoFiles;
	bool hasErrors = false;

	if (collectInputs(args, isoFiles, hasErrors, acceptsIso, "is not an ISO file, skipping.", &noScanDir)) {
		return 1;
	}

	if (GlobalState::g_operationCancelled.load()) {
		verboseWarn(args.silentMode, "Mount operation cancelled by user.");
	}

	return executeMountBatch(args, isoFiles, hasErrors,
		noScanDir ? "No ISO files to mount." : "No ISO files found to mount.");
}
