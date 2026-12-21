// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file filterPrompt.cppm
 * @brief Interactive filter input and selection updates.
 */

export module isocmd.filter.ui.filterPrompt;

import std;
import isocmd.filter.backend.filterEngine;
import isocmd.filter.ui.filterPreview;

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
