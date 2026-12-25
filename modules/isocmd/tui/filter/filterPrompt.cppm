// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file filterPrompt.cppm
 * @brief Interactive filter input and selection updates.
 */

export module isocmd.tui.filter.filterPrompt;

import std;
import isocmd.common.filter.backend.filterEngine;
import isocmd.tui.filter.filterPreview;

/**
 * @brief Borrowed list state for one prompt. Preview and commit use the same source.
 */
export struct FilterPrompt {
	FilterCommitContext commit;
	FilterPreviewContext preview;
	std::function<void()> repaintList;
	bool* sortAfterCommit = nullptr;
};

/**
 * @brief Read filter expressions with live preview and save accepted queries to history.
 */
export void runFilterPrompt(FilterPrompt ctx);
