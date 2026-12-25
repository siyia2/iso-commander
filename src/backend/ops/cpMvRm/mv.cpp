
/**
 * @file mv.cpp
 * @brief File moves, same-device renames and source cleanup.
 */
module isocmd.backend.ops.cpMvRm.engine;

import std;
// SPDX-License-Identifier: GPL-3.0-or-later

import isocmd.backend.infra.cancellation;
import isocmd.backend.ops.shared.diagnostics;

/**
 * @brief Account for a successful rename without copying the file.
 */
bool renameTransfer(OperationContext& ctx, const TransferPaths& paths, std::size_t fileSize) {
	std::error_code ec;
	fs::rename(paths.srcPath, paths.destPath, ec);
	if (ec) {
		return false;
	}
	if (ctx.completedBytes) {
		ctx.completedBytes->fetch_add(fileSize, std::memory_order_relaxed);
	}
	return logOperationResult(ctx, paths, true, {});
}

/**
 * @brief Report a source left behind after a successful destination copy.
 * The copy still counts as completed and is eligible for import.
 */
static void reportRetainedSource(OperationContext& ctx, const TransferPaths& paths) {
	ctx.records.push_back({diagnostics::Kind::RetainedSource, diagnostics::Outcome::Failed,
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
	if (renameTransfer(ctx, paths, fileSize)) {
		return true;
	}

	std::error_code ec;
	if (!bufferedCopyWithProgress(paths.srcPath, paths.destPath, ctx.completedBytes, ec, ctx.recovery)) {
		return logOperationResult(ctx, paths, false, ec);
	}
	if (!fs::remove(paths.srcPath, ec)) {
		reportRetainedSource(ctx, paths);
		return true;
	}
	return logOperationResult(ctx, paths, true, {});
}
