// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.input.lineEditor.lineEditor;
import isocmd.core.lists;
import isocmd.core.sharedRefreshState;
import isocmd.select.selectShared;
import isocmd.filter.backend.filterState;
import isocmd.filter.ui.filterPrompt;
import isocmd.filter.ui.filterPreview;
import isocmd.input.history;
import isocmd.input.lineEditor.promptCompletion;
import isocmd.ui.display.display;
import isocmd.ui.display.printList;
import isocmd.ui.display.lineEditorResize;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.display.stringListView;
import isocmd.ui.display.themes;

namespace {

struct FilterPromptContext {
	FilterCommitContext commit;
	bool& filterHistory;
	bool isUnmount = false;
	bool toggleFullListUmount = false;
	std::function<void()> repaintList = nullptr;
	FilterPreviewContext preview;
};

} // namespace

// ─── Constants ───────────────────────────────────────────────────────────────

namespace AnsiEscape {

	// From the row below a prompt back onto the prompt row, cleared.
	constexpr const char* REWIND_TO_PROMPT_ROW = "\033[1A\r\033[K";

} // namespace AnsiEscape

// ─── Prompt-row Convention ───────────────────────────────────────────────────
//
// Every prompt in this file is a SINGLE line (no leading "\n"), so line editor's
// own cursor bookkeeping never has to cope with a multi-line prompt.
//
// The filter prompt REPLACES the select prompt in place: it is drawn on the
// select prompt's row, under the blank separator row that is already there.
//
//  - Entry: the caller's prompt was submitted (Enter or a hotkey, which now
//    both echo a newline), so the cursor is one row below the prompt row.
//    runFilterLoop rewinds onto that row once, then calls line editor.
//  - Every exit (success, Esc, Ctrl+D) leaves the cursor one row below the
//    filter prompt row, so the caller needs no fix-up and rewinds once.
//  - A failed commit rewinds onto the prompt row and prompts again.
//  - applyFilterCore does no cursor movement; runFilterLoop owns all of it.
//  - The preview renderer prints its blank separator row after repainting.
//  - The resize path delegates live-preview repainting to filterPreview.cpp.

// ─── History Helpers ─────────────────────────────────────────────────────────

/**
 * @brief Saves a search query to line editor history.
 *
 * Sets @p filterHistory to true, optionally loads history first, appends the
 * query, persists it, and clears the in-memory history list.
 *
 * @param query The query string to save.
 * @param alreadyLoaded If true, skips loadHistory (caller loaded before prompt).
 */
static void saveQueryToHistory(
    const std::string& query,
    bool& filterHistory,
    bool alreadyLoaded = false)
{

	filterHistory = true;

	if (!alreadyLoaded)
	    loadHistory(filterHistory);

	editorAddHistory(query);
	saveHistory(filterHistory);
	editorClearHistory();

}

// ─── Resize Handling ─────────────────────────────────────────────────────────

/**
 * @brief Repaints the display in response to a terminal resize.
 *
 * Delegates live-preview repainting to the preview implementation. If live
 * preview is unavailable, falls back to the normal list renderer or the
 * caller-provided repaint callback.
 *
 * Fallback order:
 *   1. Live preview repaint (repaintLivePreviewOnResizeIfConfigured).
 *   2. Full printList() render when @c ctx.preview has a listType and the pending
 *      selection wiring (pendingIndices / hasPendingProcess / state) is set;
 *      renders @p previewSource with showPendingIndices=true and clearFirst.
 *   3. @c ctx.repaintList callback, if provided. The line-editor buffer and
 *      cursor are saved/restored around the callback so the user's in-progress
 *      input survives the repaint.
 *
 * @param ctx Current filter context.
 * @param previewSource Source list displayed by the current operation.
 */
static void repaintOnResize(
    FilterPromptContext& ctx,
    const std::vector<std::string>& previewSource)
{

	if (repaintLivePreviewOnResizeIfConfigured())
	    return;

	if (ctx.preview.pendingIndices &&
	    ctx.preview.hasPendingProcess &&
	    ctx.preview.state &&
	    !ctx.preview.listType.empty()) {
		std::size_t page = ctx.commit.currentPage;

		printList(
		    StringListView(previewSource),
		    ctx.preview.listType,
		    ctx.preview.listSubType,
		    PrintListContext{
				.pendingIndices = *ctx.preview.pendingIndices,
				.hasPendingProcess = *ctx.preview.hasPendingProcess,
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

// ─── Cancellation ────────────────────────────────────────────────────────────

/**
 * @brief Handles prompt cancellation via EOF (Ctrl+D) or Escape.
 *
 * Emits a newline when @p raw is null (Ctrl+D), marks the screen for clearing
 * when a live-preview frame was painted during the session, and clears
 * line-editor history.
 *
 * @note The newline is emitted only for EOF (null @p raw), not for Escape;
 *       Escape already leaves the cursor one row below the prompt.
 *
 * @param raw Raw line editor result.
 * @param ctx Current filter context.
 */
static void handleFilterCancel(
    const EditorLine& raw,
    FilterPromptContext& ctx)
{

	if (!raw)
	    std::cout << "\n";

	if (livePreviewWasRepainted())
	    ctx.commit.needsClrScrn = true;

	editorClearHistory();

}

// ─── Interactive Filter Driver ────────────────────────────────────────────────

/**
 * @brief Runs the interactive filter prompt and commits a query on Enter.
 *
 * Manages the line editor preview session, history, resize callback, cancellation,
 * and filter-commit lifecycle.
 *
 * Loop contract: on each iteration, resetLivePreviewIteration() primes a fresh
 * preview session, editLineWithResize() reads one line, and
 * deactivateLivePreview() ends the session. A null line editor result or a
 * leading Escape (0x1B) cancels via handleFilterCancel(). Otherwise the query
 * is committed by applyFilterCore(); on success the query is saved to history
 * and @p onSuccess runs; on failure the prompt row is rewound and the loop
 * repeats (including empty submissions). Line-editor history is loaded once, before the loop, so the
 * alreadyLoaded=true save path is used.
 *
 * @param promptText Single-line prompt displayed by the line editor.
 * @param ctx Mutable filter context.
 * @param onSuccess Callback invoked after a successful filter commit.
 */
static void runFilterLoop(
    const std::string& promptText,
    FilterPromptContext& ctx,
    const std::function<void()>& onSuccess)
{

	ctx.filterHistory = true;
	loadHistory(ctx.filterHistory);

	// Installs the preview line editor hook and restores it on scope exit.
	LivePreviewLineEditorGuard livePreviewGuard;

	const std::vector<std::string>& previewSource =
	    ctx.commit.sourceOverride ? *ctx.commit.sourceOverride : ctx.commit.files;

	configureLivePreview(ctx.preview, previewSource,
	                     displayConfig::toggleNamesOnly && !ctx.isUnmount,
	                     ctx.isUnmount && !ctx.toggleFullListUmount);

	const auto resizeRepaint = [&]() {

		repaintOnResize(ctx, previewSource);

	};

	while (true) {
		SyncOutput promptFrame;
		std::cout << AnsiEscape::REWIND_TO_PROMPT_ROW;
		resetLivePreviewIteration();

		EditorLine raw = editLineWithResize(promptText, resizeRepaint);

		deactivateLivePreview();

		if (!raw || (*raw)[0] == 27) {
			handleFilterCancel(raw, ctx);
			break;
		}

		std::string query(*raw);

		if (applyFilterCore(query, ctx.commit,
		                    displayConfig::toggleNamesOnly && !ctx.isUnmount,
		                    ctx.isUnmount && !ctx.toggleFullListUmount)) {
			saveQueryToHistory(query, ctx.filterHistory, true);
			onSuccess();
			break;
		}

	}

}

// ─── Shared Filter Workflow ──────────────────────────────────────────────────

/**
 * @brief Core implementation shared by all filter entry points.
 *
 * Configures line editor, constructs the filter context, and runs the interactive
 * filter workflow for the requested operation.
 *
 * The entry points validate the filter command before constructing the context.
 * Sets the session refresh-suppression flag for the duration (via a scope guard that restores
 * it on exit), restores Page Up/Page Down to history navigation, resets custom
 * select keybindings, and binds Escape to exit_handler before running the
 * loop. The filter prompt is themed via getFilterTheme("", false).
 *
 * @param ctx Caller-owned commit state and prompt rendering context.
 * @param need2Sort Optional flag requesting resort after a successful filter.
 */
static void runSharedFilterFlow(
    FilterPromptContext& ctx,
    bool* need2Sort)
{

	std::optional<AtomicFlagGuard> suppressGuard;
	if (ctx.preview.state)
	    suppressGuard.emplace(ctx.preview.state->suppressPendingRefresh);

	editorBindKeySequence(
	    "\x1b[5~",
	    editorPreviousHistory);

	editorBindKeySequence(
	    "\x1b[6~",
	    editorNextHistory);

	reset_custom_keybindingsForSelect();

	editorBindKeySequence("\x1b", exit_handler);

	const LineEditorAndPromptTheme ft = getFilterTheme("", false);

	std::string prompt(ft.filter);
	prompt.append("Filter: ").append(ft.reset);

	auto onSort = [&]() {

		if (need2Sort)
		    *need2Sort = true;

	};

	runFilterLoop(prompt, ctx, onSort);

}

// ─── Public API ──────────────────────────────────────────────────────────────

/**
 * @brief Filter entry point for ISO file operations (mount, unmount, etc.).
 *
 * Selects the appropriate source list and configures the shared filter
 * workflow with the ISO operation's rendering and state information.
 *
 * Base source selection: the original list is ALWAYS used as the search
 * source — mounted ISO dirs for unmount, or the global ISO list for all other
 * operations — so each committed filter starts fresh instead of narrowing the
 * previous result. The already-filtered list is only the destination
 * (@c filteredFiles). When @c ctx.state is present, rendering is wired as
 * "MOUNTED_ISOS" (unmount) or "ISO_FILES" (other) with the state's
 * pending-selection fields.
 *
 * @param inputString Original command input.
 * @param filteredFiles Destination filtered list.
 * @param isoDirs Mounted ISO directories.
 * @param isUnmount Whether this is an unmount operation.
 * @param ctx Optional caller-owned filter state and callbacks.
 *
 * @return True when the input was handled as a filter request.
 */
bool handleFilteringForISO(
    const std::string& inputString,
    std::vector<std::string>& filteredFiles,
    const std::vector<std::string>& isoDirs,
    bool isUnmount,
    FilterEntryContext ctx)
{

	if (inputString != "/")
	    return false;

	// Always search the original list, never the previous filter's result.
	const std::vector<std::string>& baseSource =
	    isUnmount ? isoDirs : GlobalState::globalIsoFileList;

	FilterPromptContext promptContext{
		.commit = {filteredFiles, *ctx.isFiltered, *ctx.needsClrScrn,
		           *ctx.currentPage, &baseSource},
		.filterHistory = *ctx.filterHistory,
		.isUnmount = isUnmount,
		.toggleFullListUmount = displayConfig::toggleFullListUmount,
		.repaintList = std::move(ctx.repaintList),
		.preview = {}
	};

	if (ctx.state) {
		promptContext.preview = {
			.listType = isUnmount ? "MOUNTED_ISOS" : "ISO_FILES",
			.listSubType = isUnmount ? "" : ctx.state->listSubtype,
			.pendingIndices = &ctx.state->pendingIndices,
			.hasPendingProcess = &ctx.state->hasPendingProcess,
			.state = ctx.state
		};
	}

	runSharedFilterFlow(promptContext, nullptr);
	return true;

}

/**
 * @brief Filter entry point for convert-to-ISO operations.
 *
 * Configures the shared filter workflow with the image-conversion list
 * rendering context and optional caller-owned state.
 *
 * Filtering is single-level: every prompt filters from @p sourceFiles (the
 * original unfiltered image list), never from @p files (which may already be
 * the current filtered view). A second filter therefore replaces the previous
 * result instead of narrowing it.
 *
 * When @c ctx.state is present, rendering is wired as "IMAGE_FILES" with
 * sub-type "convert2iso".
 *
 * @param inputString Original command input.
 * @param files Image files to filter (the current display list).
 * @param sourceFiles Original unfiltered image list used as the filter
 *        corpus on every prompt.
 * @param ctx Optional caller-owned filter state and callbacks.
 */
void handleFilteringConvert2ISO(
    const std::string& inputString,
    std::vector<std::string>& files,
    const std::vector<std::string>& sourceFiles,
    FilterEntryContext ctx)
{

	if (inputString != "/")
	    return;

	FilterPromptContext promptContext{
		.commit = {files, *ctx.isFiltered, *ctx.needsClrScrn,
		           *ctx.currentPage, &sourceFiles},
		.filterHistory = *ctx.filterHistory,
		.repaintList = std::move(ctx.repaintList),
		.preview = {}
	};

	if (ctx.state) {
		promptContext.preview = {
			.listType = "IMAGE_FILES",
			.listSubType = "convert2iso",
			.pendingIndices = ctx.pendingIndices,
			.hasPendingProcess = ctx.hasPendingProcess,
			.state = ctx.state
		};
	}

	runSharedFilterFlow(promptContext, ctx.need2Sort);

}
