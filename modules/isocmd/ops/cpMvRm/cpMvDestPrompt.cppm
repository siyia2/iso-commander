// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cpMvDestPrompt.cppm
 * @brief Destination prompts and overwrite options for copy and move operations.
 */

export module isocmd.operations.cpMvRm.cpMvDestPrompt;

import std;

import isocmd.operations.cpMvRm.cpMvRm;

/**
 * @brief Confirm deletion or populate a validated transfer destination.
 * Return false on cancellation or rejection. History edits remain local.
 */
export bool promptForFileOperation(FileOperationOptions& options, const std::vector<std::vector<int>>& chunks,
	bool& resetFilter, bool& filterHistory);
