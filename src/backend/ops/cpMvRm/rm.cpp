// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file rm.cpp
 * @brief File removal and per-path result reporting.
 */

module isocmd.backend.ops.cpMvRm.engine;

import std;
import isocmd.backend.ops.shared.diagnostics;
import isocmd.backend.infra.cancellation;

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

	const bool cancelled = GlobalState::g_operationCancelled.load(std::memory_order_acquire);
	std::error_code ec;

	if (!cancelled && fs::remove(srcPath, ec)) {
		if (ctx.completedBytes) {
			ctx.completedBytes->fetch_add(fileSize, std::memory_order_relaxed);
		}
		ctx.records.push_back({diagnostics::Kind::Removal, diagnostics::Outcome::Completed,
			diagnostics::Error::None, std::string(srcDir), std::string(srcFile), {}, {}});
		if (ctx.completedTasks) {
			ctx.completedTasks->fetch_add(1, std::memory_order_acq_rel);
		}
		return;
	}

	using diagnostics::Error;
	const auto error = cancelled ? Error::Cancelled :
		(!ec || ec == std::errc::no_such_file_or_directory) ? Error::MissingFile :
		(ec == std::errc::permission_denied || ec == std::errc::operation_not_permitted) ? Error::NoAccess : Error::Failed;
	ctx.records.push_back({diagnostics::Kind::Removal, diagnostics::Outcome::Failed,
		error, std::string(srcDir), std::string(srcFile), {}, {}});
	ctx.accountFailure(cancelled);
}
