
/**
 * @file mv.cpp
 * @brief File moves, same-device renames and source cleanup.
 */
module isocmd.common.ops.cpMvRm.engine;

import std;
import isocmd.common.util.stringManipulation;
// SPDX-License-Identifier: GPL-3.0-or-later

import isocmd.common.infra.cancellation;
import isocmd.common.ui.display.themes;
import isocmd.common.ui.display.sourcePath;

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
	const auto* theme = getActiveTheme();
	const bool original = globalTheme == "original";
	const auto label = original ? UI::Palette::Red : theme->secondary;
	const auto path = original ? UI::Palette::Yellow : theme->warning;
	const auto source = buildDisplaySrc(paths.srcDir, paths.srcFile);
	std::string msg;
	msg.reserve(160 + source.size());
	appendText(msg, {label, "✗ ", path, source, resolveVerboseTheme().label, ": ", label,
	                 "RemoveSrcFailed", UI::Palette::BoldReset});
	ctx.reporter.addError(std::move(msg));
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
