// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file prompt.cpp
 * @brief Interactive filter submission and prompt history.
 */

module isocmd.frontend.tui.filter.prompt;

import std;
import isocmd.frontend.common.editor.lineEditor;
import isocmd.backend.infra.refreshState;
import isocmd.backend.infra.scopeGuards;
import isocmd.frontend.common.prompts.pause;
import isocmd.backend.filter.engine;
import isocmd.frontend.tui.input.history;
import isocmd.frontend.common.editor.bindings.hotkeys;
import isocmd.frontend.common.editor.bindings.completion;
import isocmd.backend.config.display;
import isocmd.frontend.tui.list.print;
import isocmd.frontend.common.prompts.resize;
import isocmd.frontend.common.terminal.syncOutput;
import isocmd.frontend.tui.list.view;
import isocmd.backend.display.themes;

/**
 * Prompt-row Convention
 * Every prompt in this file is a SINGLE line (no leading "\n"), so line editor's
 * own cursor bookkeeping never has to cope with a multi-line prompt.
 * The filter prompt REPLACES the select prompt in place: it is drawn on the
 * select prompt's row, under the blank separator row that is already there.
 * Entry: the caller's prompt was submitted (Enter or a hotkey, which now
 * both echo a newline), so the cursor is one row below the prompt row.
 * runFilterPrompt rewinds onto that row once, then calls line editor.
 * Every exit (success, Esc, Ctrl+D) leaves the cursor one row below the
 * filter prompt row, so the caller needs no fix-up and rewinds once.
 * A failed commit rewinds onto the prompt row and prompts again.
 * applyFilterCore does no cursor movement; runFilterPrompt owns all of it.
 * The preview renderer prints its blank separator row after repainting.
 * The resize path delegates live-preview repainting to livePreview.cpp.
 */

/**
 * @brief Redraw the active preview or restore the caller's list and filter input.
 */
static void repaintOnResize(FilterPrompt& ctx, const std::vector<std::string>& previewSource) {
	if (repaintLivePreviewOnResizeIfConfigured()) {
		return;
	}

	if (ctx.preview.pendingIndices &&
		ctx.preview.hasPendingSelection &&
		ctx.preview.state &&
		!ctx.preview.listType.empty()) {
		std::size_t page = ctx.commit.currentPage;

		printList(
			StringListView(previewSource),
			ctx.preview.listType,
			ctx.preview.listSubType,
			PrintListContext{
				.pendingIndices = *ctx.preview.pendingIndices,
				.hasPendingSelection = *ctx.preview.hasPendingSelection,
				.currentPage = page,
				.state = ctx.preview.state,
				.clearFirst = true,
				.showPendingIndices = true,
				.showSourceIndices = false
			});
	} else if (ctx.repaintList) {
		const std::string savedLine(
			editorLineBuffer ? editorLineBuffer : "");

		const int savedPoint = editorCursor;

		ctx.repaintList();

		editorReplaceLine(savedLine);
		editorCursor = std::min(savedPoint, editorBufferEnd);
	}
}

/**
 * @brief Read filter expressions with live preview and save accepted queries to history.
 */
void runFilterPrompt(FilterPrompt ctx) {
	std::optional<AtomicFlagGuard> suppress;
	if (ctx.preview.state) {
		suppress.emplace(ctx.preview.state->refresh.suppressPendingRefresh);
	}
	reset_custom_keybindingsForSelect(); // history navigation and Escape
	const auto theme = getFilterTheme("", false);
	const auto prompt = theme.filter + "Filter: " + theme.reset;
	loadHistory(HistoryKind::FilterTerm);
	LivePreviewLineEditorGuard guard;
	const auto& source = ctx.commit.sourceOverride ? *ctx.commit.sourceOverride : ctx.commit.files;
	const bool mounted = ctx.preview.listType == "MOUNTED_ISOS";
	const bool names = displayConfig::toggleNamesOnly && !mounted;
	const bool unmountKey = mounted && !displayConfig::toggleFullListUmount;
	configureLivePreview(ctx.preview, source, names, unmountKey);
	for (;;) {
		SyncOutput frame;
		rewindToPromptRow();
		resetLivePreviewIteration();
		auto query = editLineWithResize(prompt, [&] { repaintOnResize(ctx, source); });
		deactivateLivePreview();
		if (!query || query->starts_with('\x1b')) {
			if (!query) {
				std::cout << "\n";
			}

			if (livePreviewWasRepainted()) {
				ctx.commit.needsScreenClear = true;
			}

			break;
		}
		if (!applyFilterCore(*query, ctx.commit, names, unmountKey)) {
			continue;
		}
		editorAddHistory(*query);
		saveHistory(HistoryKind::FilterTerm);
		if (ctx.sortAfterCommit) {
			*ctx.sortAfterCommit = true;
		}
		break;
	}
	editorClearHistory();
}
