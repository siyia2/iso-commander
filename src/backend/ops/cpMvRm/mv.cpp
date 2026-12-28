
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
 * @brief Rename regular entries only. Copy link contents before removing the source link.
 *
 * @par Security: 03 — Preserve ownership
 * A rename moves the existing inode. Leave its UID and GID unchanged,
 * including when other hard links exist. A fallback copy creates a new
 * file and follows the copy ownership policy instead.
 */
bool renameTransfer(OperationContext& ctx, const TransferPaths& paths, std::size_t fileSize, std::error_code& ec) {
	ec.clear();
	posix::Stat entry{};
	const bool unchanged = posix::lstat(paths.srcPath.c_str(), &entry) == 0 &&
		posix::isRegular(entry.st_mode) && ctx.policy.unchanged(paths.srcPath);
	if (GlobalState::g_operationCancelled.load(std::memory_order_acquire)) {
		ec = std::make_error_code(std::errc::operation_canceled);
		return false;
	}
	if (!unchanged) {
		return false;
	}
	const auto from = paths.srcPath.c_str(), to = paths.destPath.c_str();
	if (ctx.policy.publish(posix::kAT_FDCWD, from, to) != 0) {
		ec = {posix::error(), std::generic_category()};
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
	std::error_code ec;
	if (renameTransfer(ctx, paths, fileSize, ec)) {
		return true;
	}

	if (ec == std::errc::file_exists || ec == std::errc::operation_canceled) {
		return logOperationResult(ctx, paths, false, ec);
	}
	if (!bufferedCopyWithProgress(paths.srcPath, paths.destPath, ctx.completedBytes, ec, ctx.recovery, ctx.policy)) {
		return logOperationResult(ctx, paths, false, ec);
	}
	if (!ctx.policy.unchanged(paths.srcPath) || !fs::remove(paths.srcPath, ec)) {
		reportRetainedSource(ctx, paths);
		return true;
	}
	return logOperationResult(ctx, paths, true, {});
}
