// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cpMvRm.cpp
 * @brief Shared validation and dispatch for copy, move and removal operations.
 */

module isocmd.ops.cpMvRm.cpMvRm;

import std;
import isocmd.platform.posix;
import isocmd.core.globalMutexes;
import isocmd.core.cancellation;
import isocmd.ui.display.display;
import isocmd.ui.display.themes;
import isocmd.ui.info.verbose;
import isocmd.util.stringManipulation;

// Declarations used only by this file (moved out of the module interface).
/**
 * @brief Record a file-operation error with the corresponding source and destination context.
 */
void reportErrorCpMvRm(
	OperationContext& ctx,
	std::string_view errorType,
	std::string_view srcDir,
	std::string_view srcFile,
	std::string_view destDir,
	std::string_view errorDetail
);

namespace fs = std::filesystem;

/**
 * @brief Reports a categorized copy/move/delete error.
 *
 * Builds a color-coded error message, adds it to the reporter, increments
 * failedTasks, and marks the operation unsuccessful.
 */
void reportErrorCpMvRm(
	OperationContext& ctx,
	std::string_view errorType,
	std::string_view srcDir,
	std::string_view srcFile,
	std::string_view destDir,
	std::string_view errorDetail
)
{

	const auto vt = getVerboseTheme();
	const auto label = resolveVerboseTheme().label;
	const std::string displaySrc = buildDisplaySrc(srcDir, srcFile);

	std::string errorMsg;
	errorMsg.reserve(256 + displaySrc.size() + errorDetail.size());

	errorMsg.append(vt.red).append("✗ ");
	if (errorType == "same_file") {
		appendText(errorMsg, {vt.yellow, srcDir, "/", srcFile, label, ": ", vt.red, "SameFile"});
	} else if (errorType == "source_missing") {
		appendText(errorMsg, {vt.yellow, displaySrc, label, ": ", vt.purple, "MissingFile"});
	} else if (errorType == "overwrite_failed") {
		appendText(errorMsg, {vt.yellow, destDir, srcFile, label, ": ", vt.red, "OverwriteFailed"});
	} else if (errorType == "file_exists") {
		appendText(errorMsg, {vt.yellow, displaySrc, label, " → ", vt.yellow, destDir, srcFile, label, ": ",
		                      vt.red, "ISOalrExists (use -o)"});
	} else if (errorType == "remove_after_move") {
		appendText(errorMsg, {vt.yellow, displaySrc, label, ": ", vt.red, "RemoveSrcFailed"});
	} else if (errorType == "missing_file") {
		appendText(errorMsg, {vt.yellow, displaySrc, label, ": ", vt.purple, "MissingFile"});
	} else {
		errorMsg.append(errorDetail);
	}
	errorMsg.append(vt.reset);

	ctx.reporter.addError(std::move(errorMsg));

	if (ctx.failedTasks) {
		ctx.failedTasks->fetch_add(1, std::memory_order_acq_rel);
	}

	ctx.operationSuccessful.store(false, std::memory_order_release);

}

/**
 * @brief Logs the final result of a move or copy operation.
 *
 * Updates the reporter and the operation-context counters.
 */
void logOperationResult(
	OperationContext& ctx,
	bool success,
	bool cancelled,
	const std::error_code& ec,
	std::string_view srcDir,
	std::string_view srcFile,
	std::string_view destDirProcessed,
	std::string_view destFile
)
{

	const CpMvRmColors colors = getCpMvRmColors();
	const std::string displaySrc = buildDisplaySrc(srcDir, srcFile);

	if (!success || ec) {
		if (cancelled && ctx.cancelledTasks) ctx.cancelledTasks->fetch_add(1, std::memory_order_relaxed);
		const std::string_view errorDetail = cancelled ? "Cancelled" :
			(ec == std::errc::permission_denied || ec == std::errc::operation_not_permitted) ? "NoAccess" :
			(ec == std::errc::no_such_file_or_directory) ? "MissingFile" :
			(ec == std::errc::no_space_on_device) ? "NoSpace" : "Failed";

		std::string msg;
		msg.reserve(
			128 + displaySrc.size() +
			destDirProcessed.size() +
			errorDetail.size()
		);

		appendText(msg, {colors.error_label, "✗ ", colors.error_path, displaySrc, colors.success_label, " → ",
		                 colors.error_path, destDirProcessed, destFile, colors.success_label, ": ",
		                 errorDetail == "MissingFile" ? getConversionThemeStrings().missingLabel
		                                              : colors.error_label,
		                 errorDetail, UI::Palette::BoldReset});

		ctx.reporter.addError(std::move(msg));

		if (ctx.failedTasks) {
			ctx.failedTasks->fetch_add(1, std::memory_order_acq_rel);
		}

		ctx.operationSuccessful.store(false, std::memory_order_release);
	} else {
		std::string msg;
		msg.reserve(128 + displaySrc.size() + destDirProcessed.size() + destFile.size());

		appendText(msg, {colors.success_path, "✓ ", displaySrc, colors.success_label, " → ", colors.dest_path,
		                 destDirProcessed, destFile, UI::Palette::BoldReset});

		ctx.reporter.addSuccess(std::move(msg));

		if (ctx.completedTasks) {
			ctx.completedTasks->fetch_add(1, std::memory_order_acq_rel);
		}
	}

	// Batching happens automatically inside reporter.addSuccess/addError.

}

namespace {

	/**
	 * @brief Parses a semicolon-separated list of destination directories.
	 *
	 * Empty entries produced by a trailing semicolon are preserved, matching
	 * the original inline parsing behaviour.
	 *
	 * @param destinationInput Semicolon-separated destination directory string.
	 * @return Normalized destination directory strings in input order.
	 */
	std::vector<std::string> parseDestinationDirs(
		const std::string& destinationInput
	)
	{

		std::vector<std::string> destDirs;

		std::istringstream iss(destinationInput);
		std::string destDir;

		while (std::getline(iss, destDir, ';')) {
			destDirs.push_back(fs::path(destDir).string());
		}

		return destDirs;

	}

	/**
	 * @brief Records a destination for batched database registration.
	 */
	void collectImportableDestination(const DestinationCheckParams& params)
	{
		if (params.importableDestPaths && params.destPathsMutex) {
			std::lock_guard<std::mutex> lock(*params.destPathsMutex);
			params.importableDestPaths->push_back(params.paths.destPath.string());
		}
	}

	/**
	 * @brief Collects only existing regular files from non-cancelled conflicts.
	 */
	void collectExistingDestination(const DestinationCheckParams& params)
	{
		std::error_code ec;
		const auto status = fs::symlink_status(params.paths.destPath, ec);
		if (!ec && fs::is_regular_file(status) &&
			!GlobalState::g_operationCancelled.load(std::memory_order_acquire)) {
			collectImportableDestination(params);
		}
	}

	/**
	 * @brief Checks whether a source/destination pair may proceed.
	 *
	 * Checks same-file, source-missing, and destination-exists conditions.
	 * Existing destinations are not removed here; overwrite is performed by
	 * the eventual copy/rename operation. Non-overwrite conflicts with regular
	 * files may contribute database paths without counting as successful transfers.
	 *
	 * @param ctx Operation context for error reporting.
	 * @param params Destination-check parameters.
	 * @return True if the operation may proceed.
	 */
	bool isDestinationReadyForCopyMove(
		OperationContext& ctx,
		DestinationCheckParams& params
	)
	{

		const TransferPaths& paths = params.paths;

		if (fs::absolute(paths.srcPath) == fs::absolute(paths.destPath)) {
			reportErrorCpMvRm(
				ctx, "same_file",
				paths.srcDir, paths.srcFile,
				"", ""
			);

			return false;
		}

		++params.state.validDestinations;

		if (!fs::exists(paths.srcPath)) {
			reportErrorCpMvRm(
				ctx, "source_missing",
				paths.srcDir, paths.srcFile,
				"", ""
			);

			return false;
		}

		if (!fs::exists(paths.destPath)) return true;

		if (!params.overwriteExisting) {
			collectExistingDestination(params);
			reportErrorCpMvRm(
				ctx, "file_exists",
				paths.srcDir, paths.srcFile,
				paths.destDirProcessed, ""
			);

			return false;
		}

		// The existing destination is replaced only after a successful copy.
		return true;

	}

	// Keep the legacy buffered-copy behavior for symbolic links and multiply
	// linked sources: renaming them would change the independence of the output.
	/**
	 * @brief Check whether the last destination can receive the source by rename.
	 */
	bool canRenameMultiDestSource(const fs::path& srcPath, posix::Stat& st)
	{

		return posix::lstat(srcPath.c_str(), &st) == 0 &&
			posix::isRegular(st.st_mode) && st.st_nlink == 1;

	}

	// Prefer the last eligible destination on the source filesystem. st_dev
	// is only a hint: rename can still fail across mount/subvolume boundaries.
	/**
	 * @brief Choose an eligible destination for the final rename in a multi-target move.
	 */
	std::optional<std::size_t> selectFinalRenameDestination(
		const fs::path& srcPath,
		const std::vector<std::string>& destDirs,
		bool overwriteExisting
	)
	{

		posix::Stat sourceStat {};
		if (!canRenameMultiDestSource(srcPath, sourceStat)) return std::nullopt;

		for (std::size_t i = destDirs.size(); i > 0; --i) {
			const fs::path dir(destDirs[i - 1]);
			posix::Stat destStat {};
			if (posix::stat(dir.c_str(), &destStat) != 0 ||
				destStat.st_dev != sourceStat.st_dev) continue;

			const fs::path destPath = dir / srcPath.filename();
			std::error_code ec;
			const bool exists = fs::exists(destPath, ec);
			if (ec || (exists && !overwriteExisting)) continue;
			if (exists && (fs::equivalent(srcPath, destPath, ec) || ec)) continue;
			if (exists && (fs::is_directory(destPath, ec) || ec)) continue;
			return i - 1;
		}
		return std::nullopt;

	}

	// Unlike a single-destination move, leave a failed rename to the normal
	// multi-destination copy/cleanup path so its error semantics stay unchanged.
	/**
	 * @brief Attempt the last same-device move and report whether the rename handled it.
	 */
	bool tryFinalMultiDestRename(OperationContext& ctx, const DestinationCheckParams& params)
	{

		const auto& paths = params.paths;
		posix::Stat sourceStat {};
		if (!canRenameMultiDestSource(paths.srcPath, sourceStat)) return false;

		std::error_code ec;
		// A rename between equivalent paths can report success without removing
		// the source. Never treat that case as a completed fast-path move.
		if (fs::equivalent(paths.srcPath, paths.destPath, ec)) return false;
		if (GlobalState::g_operationCancelled.load(std::memory_order_acquire)) return false;

		ec.clear();
		fs::rename(paths.srcPath, paths.destPath, ec);
		if (ec) return false;

		if (ctx.completedBytes) {
			ctx.completedBytes->fetch_add(params.fileSize, std::memory_order_relaxed);
		}
		if (ctx.changeOwnership) ctx.changeOwnership(paths.destPath);
		logOperationResult(ctx, true, false, {}, paths.srcDir, paths.srcFile,
			paths.destDirProcessed, paths.destFile);
		return true;

	}

	/**
	 * @brief Validates and dispatches one copy/move operation.
	 *
	 * Multi-destination moves copy all but the selected final destination,
	 * which may consume the source by rename. Failed renames use the original
	 * buffered-copy path; the caller cleans up any remaining source.
	 */
	void processCopyMoveDestination(
		OperationContext& ctx,
		DestinationCheckParams& params
	)
	{

		if (!isDestinationReadyForCopyMove(ctx, params)) return;

		const TransferPaths& paths = params.paths;

		bool success = false;

		if (params.op == TransferOp::Move && params.destDirCount > 1) {
			if (params.tryFinalRename && tryFinalMultiDestRename(ctx, params)) {
				success = true;
				params.state.sourceRenamed = true;
			} else {
				success = performBufferedCopyOperation(ctx, paths);
				if (success) params.state.atLeastOneCopySucceeded = true;
			}
		} else if (params.op == TransferOp::Move) {
			success = performMoveOperation(ctx, paths, params.fileSize);
		} else {
			success = performBufferedCopyOperation(ctx, paths);
		}

		if (success) collectImportableDestination(params);

	}

	/**
	 * @brief Removes the source after a successful multi-destination move.
	 *
	 * The source is removed only when at least one destination was valid and at
	 * least one copy succeeded, unless the final rename already removed it.
	 */
	void removeSourceAfterMultiDestMove(
		OperationContext& ctx,
		const fs::path& srcPath,
		std::string_view srcDir,
		std::string_view srcFile,
		TransferOp op,
		std::size_t destDirCount,
		const MultiDestState& state
	)
	{

		if (!(op == TransferOp::Move &&
				destDirCount > 1 &&
				state.validDestinations > 0 &&
				state.atLeastOneCopySucceeded &&
				!state.sourceRenamed)) {
			return;
		}

		std::error_code deleteEc;

		if (!fs::remove(srcPath, deleteEc)) {
			reportErrorCpMvRm(
				ctx,
				"remove_after_move",
				srcDir,
				srcFile,
				"",
				deleteEc.message()
			);
		}

	}

} // namespace

/**
 * @brief Handles copy, move, or delete operations for a chunk of ISO files.
 *
 * Creates a batch reporter and operation context, processes each selected
 * file, restores ownership of newly created files to the invoking user,
 * and flushes pending report messages before returning.
 *
 * @param options File-operation options.
 * @param chunk 1-based indices into options.isoFiles.
 * @param progress Progress and accounting object.
 */
void executeFileOperationChunk(
	const FileOperationOptions& options,
	const std::vector<int>& chunk,
	FileOperationProgress& progress
)
{

	// Thread-local batched reporter.
	BatchReporter reporter(
		verboseSets.operationCompleted,
		verboseSets.operationFailed,
		GlobalMutexes::resultSetsMutex,
		50
	);

	std::atomic<bool> operationSuccessful(true);

	// Resolve the real user for ownership changes.
	posix::uid_t real_uid;
	posix::gid_t real_gid;

	std::string real_username;
	std::string real_groupname;

	getRealUserId(
		real_uid,
		real_gid,
		real_username,
		real_groupname
	);

	OperationContext ctx{
		.reporter = reporter,
		.completedTasks = &progress.completedTasks,
		.failedTasks = &progress.failedTasks,
		.operationSuccessful = operationSuccessful,
		.changeOwnership = [&](const fs::path& path) {

			posix::chown(path.c_str(), real_uid, real_gid);

		},
		.completedBytes = &progress.completedBytes,
		.cancelledTasks = progress.cancelledTasks,
	};

	// Parse destinations.
	const std::vector<std::string> destDirs =
		parseDestinationDirs(options.destinationInput);

	const TransferOp op =
		options.operation == FileOperation::Move ? TransferOp::Move : TransferOp::Copy;

	// Process each selected file.
	for (const int chunkIdx : chunk) {
		const std::string& iso = options.isoFiles[chunkIdx - 1];

		fs::path srcPath(iso);

		if (!fs::exists(srcPath)) {
			auto [isoDir, isoFile] =
				extractDirectoryAndFilename(srcPath.native(), "cp_mv_rm");

			reportErrorCpMvRm(
				ctx, "missing_file",
				isoDir, isoFile,
				"", ""
			);

			continue;
		}

		auto [srcDir, srcFile] =
			extractDirectoryAndFilename(srcPath.native(), "cp_mv_rm");

		posix::Stat st {};

		const std::size_t fileSize =
			(posix::stat(srcPath.c_str(), &st) == 0)
			? static_cast<std::size_t>(st.st_size)
			: 0;

		if (options.operation == FileOperation::Remove) {
			performDeleteOperation(
				ctx,
				srcPath,
				srcDir,
				srcFile,
				fileSize
			);

			continue;
		}

		MultiDestState state;

		const auto renameIndex = op == TransferOp::Move && destDirs.size() > 1
			? selectFinalRenameDestination(srcPath, destDirs, options.overwriteExisting)
			: std::nullopt;

		// Keep the relative order of all other destinations and process the
		// selected rename candidate only after every other copy was attempted.
		for (std::size_t i = 0; i < destDirs.size(); ++i) {
			const std::size_t index = !renameIndex || i < *renameIndex ? i :
				(i + 1 == destDirs.size() ? *renameIndex : i + 1);
			fs::path destPath = fs::path(destDirs[index]) / srcPath.filename();

			// Use the joined path for display, including its directory separator.
			const std::string_view displayDest = destPath.native();
			const auto fileOffset = displayDest.find_last_of('/') + 1;

			DestinationCheckParams destParams{
				.paths = {
					.srcPath = srcPath,
					.destPath = destPath,
					.srcDir = srcDir,
					.srcFile = srcFile,
					.destDirProcessed = displayDest.substr(0, fileOffset),
					.destFile = displayDest.substr(fileOffset),
				},
				.op = op,
				.overwriteExisting = options.overwriteExisting,
				.fileSize = fileSize,
				.destDirCount = destDirs.size(),
				.tryFinalRename = renameIndex && index == *renameIndex,
				.state = state,
				.importableDestPaths = &progress.importableDestPaths,
				.destPathsMutex = &progress.destPathsMutex,
			};

			processCopyMoveDestination(ctx, destParams);
		}

		// Multi-destination move cleanup.
		removeSourceAfterMultiDestMove(
			ctx,
			srcPath,
			srcDir,
			srcFile,
			op,
			destDirs.size(),
			state
		);
	}

	// Flush any remaining batched messages.
	reporter.flush();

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
 * @brief Bind per-worker transfer reporting to the batch's shared results.
 */
BatchReporter::BatchReporter(std::unordered_set<std::string>& globalIsos,
	std::unordered_set<std::string>& globalErrors,
	std::mutex& mutex,
	std::size_t batchSize) : globalIsos_(globalIsos), globalErrors_(globalErrors),
                             mutex_(mutex), batchSize_(batchSize) {}

/**
 * @brief Buffer a successful file operation for the next report flush.
 */
void BatchReporter::addSuccess(std::string msg) {

	localIsos_.push_back(std::move(msg));
	tryFlush();

}

/**
 * @brief Buffer a failed file operation for the next report flush.
 */
void BatchReporter::addError(std::string msg) {

	localErrors_.push_back(std::move(msg));
	tryFlush();

}

/**
 * @brief Publish the accumulated results to the shared batch state.
 */
void BatchReporter::flush() {

	if (!localIsos_.empty() || !localErrors_.empty()) {
		std::lock_guard<std::mutex> lock(mutex_);
		globalIsos_.insert(std::make_move_iterator(localIsos_.begin()),
			std::make_move_iterator(localIsos_.end()));
		globalErrors_.insert(std::make_move_iterator(localErrors_.begin()),
			std::make_move_iterator(localErrors_.end()));
		localIsos_.clear();
		localErrors_.clear();
	}

}

/**
 * @brief Publish buffered results when the reporting threshold is reached.
 */
void BatchReporter::tryFlush() {

	if (localIsos_.size() >= batchSize_ || localErrors_.size() >= batchSize_)
		flush();

}
