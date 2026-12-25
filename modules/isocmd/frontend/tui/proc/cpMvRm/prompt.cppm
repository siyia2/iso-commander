// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file prompt.cppm
 * @brief Transfer destination prompts, overwrite options and deletion confirmation.
 */

export module isocmd.frontend.tui.proc.cpMvRm.prompt;

import std;

import isocmd.backend.ops.cpMvRm.engine;

/**
 * @brief Confirm deletion or populate a validated transfer destination.
 * Return false on cancellation or rejection. History edits remain local.
 */
export bool promptForFileOperation(FileOperationOptions& options, const std::vector<std::vector<int>>& chunks,
	bool& resetFilter, bool& filterHistory);
