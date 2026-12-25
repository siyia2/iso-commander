// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file rm.cpp
 * @brief File removal and per-path result reporting.
 */

module isocmd.common.ops.cpMvRm.engine;

import std;
import isocmd.common.infra.cancellation;
import isocmd.common.ui.display.themes;
import isocmd.common.ui.display.sourcePath;
import isocmd.common.util.stringManipulation;

/**
 * @brief Deletes one file and logs the outcome.
 *
 * Respects the global cancellation flag. On success, the file size is added
 * to completedBytes and a success message is emitted. On failure, an error
 * message is reported.
 *
 * @param ctx Operation context for reporting and counters.
 * @param srcPath Full path to the file to delete.
 * @param srcDir Source directory for display.
 * @param srcFile Source filename for display.
 * @param fileSize File size in bytes.
 */
void performDeleteOperation(
	OperationContext& ctx,
	const fs::path& srcPath,
	std::string_view srcDir,
	std::string_view srcFile,
	std::size_t fileSize
) {
	const CpMvRmColors colors = getCpMvRmColors();
	const std::string displaySrc = buildDisplaySrc(srcDir, srcFile);

	const bool cancelled = GlobalState::g_operationCancelled.load(std::memory_order_acquire);
	std::error_code ec;
	std::string msg;
	msg.reserve(128 + displaySrc.size());

	if (!cancelled && fs::remove(srcPath, ec)) {
		if (ctx.completedBytes) {
			ctx.completedBytes->fetch_add(fileSize, std::memory_order_relaxed);
		}
		appendText(msg, {colors.success_path, "✓ ", displaySrc, colors.success_label, ": Deleted",
		                 UI::Palette::BoldReset});
		ctx.reporter.addSuccess(std::move(msg));
		if (ctx.completedTasks) {
			ctx.completedTasks->fetch_add(1, std::memory_order_acq_rel);
		}
		return;
	}

	const std::string_view detail = cancelled ? "Cancelled" :
		(!ec || ec == std::errc::no_such_file_or_directory) ? "MissingFile" :
		(ec == std::errc::permission_denied || ec == std::errc::operation_not_permitted) ? "NoAccess" : "Failed";
	const auto label = detail == "MissingFile" ? getConversionThemeStrings().missingLabel : colors.error_label;
	appendText(msg, {colors.error_label, "✗ ", colors.error_path, displaySrc, colors.success_label,
	                 ": ", label, detail, UI::Palette::BoldReset});
	ctx.fail(std::move(msg), cancelled);
}
