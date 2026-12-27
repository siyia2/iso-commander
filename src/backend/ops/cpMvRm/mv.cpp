
/**
 * @file mv.cpp
 * @brief File moves, same-device renames and source cleanup.
 */
module isocmd.backend.ops.cpMvRm.engine;

import std;
import isocmd.backend.platform.posix;
// SPDX-License-Identifier: GPL-3.0-or-later

import isocmd.backend.infra.cancellation;
import isocmd.backend.ops.shared.diagnostics;

/**
 * @brief Report late conflicts immediately and allow other rename failures to fall back to copying.
 */
RenameResult renameTransfer(OperationContext& ctx, const TransferPaths& paths, std::size_t fileSize) {
	if (!ctx.policy.unchanged(paths.srcPath)) {
		return RenameResult::Fallback;
	}
	const auto from = paths.srcPath.c_str(), to = paths.destPath.c_str();
	if (ctx.policy.publish(posix::kAT_FDCWD, from, to) != 0) {
		if (!ctx.policy.overwrite && posix::error() == static_cast<int>(std::errc::file_exists)) {
			ctx.record({diagnostics::Kind::Validation, diagnostics::Outcome::Failed, diagnostics::Error::Exists,
				std::string(paths.srcDir), std::string(paths.srcFile), std::string(paths.destDirProcessed), {}});
			ctx.accountFailure(false);
			return RenameResult::Conflict;
		}
		return RenameResult::Fallback;
	}
	if (ctx.completedBytes) {
		ctx.completedBytes->fetch_add(fileSize, std::memory_order_relaxed);
	}
	logOperationResult(ctx, paths, true, {});
	return RenameResult::Moved;
}

/**
 * @brief Report a source left behind after a successful destination copy.
 * The copy still counts as completed and is eligible for import.
 */
static void reportRetainedSource(OperationContext& ctx, const TransferPaths& paths) {
	ctx.record({diagnostics::Kind::RetainedSource, diagnostics::Outcome::Failed,
		diagnostics::Error::RemoveSource, std::string(paths.srcDir), std::string(paths.srcFile), {}, {}});
	if (ctx.completedTasks) {
		ctx.completedTasks->fetch_add(1, std::memory_order_acq_rel);
	}
}

/**
 * @brief Try a rename before falling back to copy and source removal.
 */
bool performMoveOperation(OperationContext& ctx, const TransferPaths& paths, std::size_t fileSize) {
	if (GlobalState::g_operationCancelled.load(std::memory_order_acquire)) {
		return logOperationResult(ctx, paths, false, std::make_error_code(std::errc::operation_canceled));
	}
	const auto result = renameTransfer(ctx, paths, fileSize);
	if (result != RenameResult::Fallback) {
		return result == RenameResult::Moved;
	}

	std::error_code ec;
	if (!bufferedCopyWithProgress(paths.srcPath, paths.destPath, ctx.completedBytes, ec, ctx.recovery, ctx.policy)) {
		return logOperationResult(ctx, paths, false, ec);
	}
	if (!ctx.policy.unchanged(paths.srcPath) || !fs::remove(paths.srcPath, ec)) {
		reportRetainedSource(ctx, paths);
		return true;
	}
	return logOperationResult(ctx, paths, true, {});
}
