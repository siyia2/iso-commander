// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mount.cpp
 * @brief Command-line ISO discovery and mount requests.
 */

module isocmd.frontend.cli.automation;

import std;
import isocmd.backend.platform.posix;
import isocmd.backend.infra.cancellation;
using namespace IsoCli;

/** @brief Directory operands use the CLI depth policy. Explicit files bypass traversal. */
int handleMount(const ParsedArgs& args) {
	if (posix::geteuid() != 0) {
		errMsg("Root privileges required for mounting ISOs.");
		return 1;
	}

	bool noScanDir = true;
	std::unordered_set<std::string> isoFiles;
	bool hasErrors = false;

	if (collectInputs(args, isoFiles, hasErrors, noScanDir)) {
		return 1;
	}

	if (GlobalState::g_operationCancelled.load()) {
		verboseWarn(args.silentMode, "Mount operation cancelled by user.");
	}

	return executeMountBatch(args, isoFiles, hasErrors,
		noScanDir ? "No ISO files to mount." : "No ISO files found to mount.");
}
