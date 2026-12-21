// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cmdAutomationUmount.cpp
 * @brief Command-line mount point selection and unmount requests.
 */

module isocmd.cli.cmdAutomation;

import std;
import isocmd.util.directoryScan;
import isocmd.input.terminalControl;
import isocmd.platform.posix;
import isocmd.infra.cancellation;

namespace fs = std::filesystem;

using namespace IsoCli;

// ─── Umount branch ──────────────────────────────────────────────────────────

/**
 * @brief Holds collected mount points and validation results.
 */
struct CollectionResult {
	std::unordered_set<std::string> mountPoints;
	bool hasErrors = false;
	bool pathHintShown = false;
	bool cancelled = false;
	bool abortImmediately = false;
};

/**
 * @brief Checks if the global operation cancellation flag has been set.
 *
 * @param[in] args Parsed command-line arguments for silent mode configuration.
 * @param[out] res Collection result structure to update cancellation metadata.
 * @param[in] message Custom warning message to display if cancelled.
 * @return true if the operation was cancelled, false otherwise.
 */
static bool checkCancellation(const ParsedArgs& args,
	CollectionResult& res,
	const char* message = "Operation cancelled by user.") {

	if (GlobalState::g_operationCancelled.load()) {
		verboseWarn(args.silentMode, message);
		res.cancelled = true;
		res.abortImmediately = true;
		return true;
	}
	return false;

}

/**
 * @brief Performs a surface scan of the specified mount directory to collect ISO mount points.
 *
 * @param[in] mntPath The directory path to scan.
 * @param[in] args Parsed command-line arguments containing silent mode configuration.
 * @param[out] res Collection result structure where discovered mount points and error flags are recorded.
 */
static void collectFromMnt(const fs::path& mntPath,
	const ParsedArgs& args,
	CollectionResult& res) {

	disableInput();
	verboseInfo(args.silentMode,
		std::string("Scanning ")
			.append(mntPath.string())
			.append(" for ISO mount points (surface scan)..."));

	directory_scan::Directory scan(mntPath);
	for (; scan; scan.advance()) {
		if (GlobalState::g_operationCancelled.load()) return;
		if (scan.directory()) scan.insertCanonical(res.mountPoints);
	}
	if (scan.error && scan.error->code() != std::errc::no_such_file_or_directory) {
		warnMsg(args.silentMode, std::string("Error scanning directory: ") + scan.error->what(), mntPath.string());
		res.hasErrors = true;
	}

}

/**
 * @brief Reports an invalid input path, showing the supported path forms only once.
 */
static void warnInvalidMountPath(const ParsedArgs& args,
	CollectionResult& res,
	std::string_view reason,
	const std::string& rawPath) {

	if (!res.pathHintShown) {
		warnMsg(args.silentMode, "Use /mnt/ISOs/, all, or mount points under /mnt/ISOs/.");
		res.pathHintShown = true;
	}
	warnMsg(args.silentMode, reason, rawPath);
	res.hasErrors = true;

}

static std::pair<fs::file_status, bool> resolveMountPath(fs::path& path, std::error_code& ec) {
	auto status = fs::status(path, ec);
	const bool direct = fs::is_directory(status);
	if (fs::status_known(status) && !direct && path.is_relative()) {
		path = fs::path("/mnt/ISOs") / path.filename();
		status = fs::status(path, ec);
	}
	return {status, direct};
}

/**
 * @brief Validates and processes a single user-specified input path.
 *
 * @param[in] rawPath The raw path string from command-line arguments.
 * @param[in] args Parsed command-line arguments containing silent mode configuration.
 * @param[out] res Collection result structure to update mount points and error flags.
 */
static void processUserPath(const std::string& rawPath,
	const ParsedArgs& args,
	CollectionResult& res) {

	fs::path path(rawPath);
	std::error_code ec;
	const auto [status, direct] = resolveMountPath(path, ec);
	if (!fs::status_known(status)) {
		warnPathError(args, rawPath, path, "status", ec);
		res.hasErrors = true;
		return;
	}
	if (!fs::is_directory(status)) {
		warnInvalidMountPath(args, res, "does not exist or is not a valid mount point, skipping.", rawPath);
		return;
	}
	const auto canonical = fs::canonical(path, ec).string();
	if (ec) {
		warnPathError(args, rawPath, path, "cannot make canonical path", ec);
		res.hasErrors = true;
	} else if (direct && canonical == "/mnt/ISOs") {
		collectFromMnt(path, args, res);
	} else if (!direct || canonical.starts_with("/mnt/ISOs/")) {
		res.mountPoints.insert(canonical);
	} else {
		warnInvalidMountPath(args, res, "is not allowed.", rawPath);
	}

}

/**
 * @brief Collects, sanitizes, and validates ISO mount points based on command-line arguments or
 * surface scans.
 *
 * @details This function examines the provided `ParsedArgs`:
 * - If no paths or the `"all"` argument is specified, it performs a surface scan of `/mnt/ISOs`.
 * - If specific paths are provided, it validates each path, enforcing that they strictly reside within
 *   the permitted `/mnt/ISOs` directory hierarchy.
 * - It monitors `GlobalState::g_operationCancelled` asynchronously during directory iterations to support
 *   responsive user cancellation.
 *
 * @param[in] args Parsed command-line arguments containing target input paths and silent-mode configurations.
 * @return CollectionResult A structure containing the validated set of mount points, error flags, and cancellation metadata.
 *
 */
static CollectionResult collectMountPoints(const ParsedArgs& args) {

	CollectionResult res;

	const bool scanAllMnt = args.paths.empty() ||
		(args.paths.size() == 1 && args.paths[0] == "all");

	if (scanAllMnt) {
		collectFromMnt("/mnt/ISOs", args, res);
		checkCancellation(args, res);
		return res;
	}

	std::unordered_set<std::string_view> seenPaths;
	for (const auto& rawPath : args.paths) {
		if (checkCancellation(args, res)) break;
		if (!seenPaths.insert(rawPath).second) continue;
		processUserPath(rawPath, args, res);
	}

	if (GlobalState::g_operationCancelled.load() && !res.cancelled) {
		verboseWarn(args.silentMode, "Umount operation cancelled by user.");
		res.cancelled = true;
	}

	return res;

}

/**
 * @brief Top-level control handler for unmounting ISO mount points supplied via command-line
 * arguments.
 *
 * @details Performs necessary privilege verification (`geteuid() == 0`), delegates path collection
 * and boundary validation to `collectMountPoints()`, and hands off validated targets to `executeMountBatch()`
 * for concurrent processing.
 *
 * - @p args Parsed command-line arguments structure containing input paths and execution flags.
 * @return int Exit status code:
 *             - `0` on complete success (including when no targets were found and no errors occurred).
 *             - `1` if root privileges are missing, path validation fails, unmount operations error out,
 *               or the task is cancelled by the user.
 */
int handleUmount(const ParsedArgs& args) {

	if (posix::geteuid() != 0) {
		errMsg("Root privileges required for unmounting ISOs.");
		return 1;
	}

	CollectionResult res = collectMountPoints(args);
	if (res.abortImmediately) return 1;

	return executeMountBatch(args, res.mountPoints, res.hasErrors, "No ISO mount points found to unmount.");

}
