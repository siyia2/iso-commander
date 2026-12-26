// SPDX-License-Identifier: GPL-3.0-or-later

/** @file import.cpp
 * @brief Import explicitly requested ISO files and directory scans.
 */

module isocmd.frontend.cli.automation;

import std;
import isocmd.frontend.util.display.themes;
import isocmd.backend.database.storage;
import isocmd.backend.infra.cancellation;

using namespace IsoCli;

/** @brief Move canonical paths into a batch, skipping unrepresentable database rows. */
static std::vector<std::string> takeImportPaths(InputSet& files, bool silent, bool& hasErrors) {
	std::vector<std::string> paths;
	paths.reserve(files.size());
	while (!files.empty() && !GlobalState::g_operationCancelled.load()) {
		auto node = files.extract(files.begin());
		// The database stores one path per line.
		if (node.value().contains('\n') || node.value().ends_with('\r')) {
			warnMsg(silent, "cannot be stored in the ISO database, skipping.", node.value());
			hasErrors = true;
			continue;
		}
		paths.push_back(std::move(node.value()));
	}
	return paths;
}

/** @brief Merge valid discoveries once, reporting partial scan failures to scripts. */
int handleImport(const ParsedArgs& args) {
	if (args.paths.empty()) {
		errMsg("import requires at least one path.");
		return 1;
	}

	InputSet files;
	bool hasErrors = false;
	if (collectInputs(args, files, hasErrors, acceptsIso, "is not an ISO file, skipping.")) {
		return 1;
	}

	const auto paths = takeImportPaths(files, args.silentMode, hasErrors);
	const auto& cancelled = GlobalState::g_operationCancelled;
	if (cancelled.load()) {
		verboseWarn(args.silentMode, "Import cancelled by user.");
		return 1;
	}
	const auto saved = saveToDatabase(paths, &cancelled);
	if (saved.status != DatabaseSaveStatus::Updated && cancelled.load()) {
		verboseWarn(args.silentMode, "Import cancelled by user.");
		return 1;
	}
	if (saved.status == DatabaseSaveStatus::Failed) {
		errMsg("Failed to update the ISO database.");
		return 1;
	}
	if (!args.silentMode && (!hasErrors || !paths.empty())) {
		std::cout << UI::Palette::BoldReset << "\nImportISO summary:\n Found:  " << paths.size()
			<< "\n New:    " << saved.added << UI::Palette::Reset << "\n\n";
	}
	return hasErrors ? 1 : 0;
}
