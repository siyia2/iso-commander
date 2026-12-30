// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file hotkeys.cpp
 * @brief Editor hotkeys, command submission and pending input restoration.
 */

/**
 * Handles interactive line editor hotkeys and turns them into commands for the active screen.
 */

module isocmd.frontend.util.editor.bindings.hotkeys;

import std;
import isocmd.frontend.util.editor.lineEditor;

/**
 * Event Driven Keys
 */

/** --- Hotkey submit helper ---------------------------------------------------
 *
 * Every hotkey submits a command by replacing the line buffer and finishing
 * the line. Finishing it with editorSubmit() uses the same native submit path as Enter.
 * The fixed prompt renderer advances one row after either kind of submission.
 * Callers no longer need any "step below the prompt row" fix-up after a hotkey.
 */

/**
 * @brief Retain the current input before a hotkey replaces the editor buffer.
 */
static void stashTypedInput() {
	RetainAndRestoreLineEditorBuffer::clearPendingInput();
	RetainAndRestoreLineEditorBuffer::g_editorPendingText.assign(
		editorLineBuffer ? editorLineBuffer : "", editorBufferEnd);
}

/**
 * @brief Replaces the line with @p command and submits it exactly as Enter would.
 *
 * @param command Text to submit through the active editor.
 * @param stash true to remember what the user had typed (restored by
 *              armPendingInputRestore on the next prompt).
 */
static int submitHotkey(const char* command, bool stash) {
	if (stash) {
		stashTypedInput();
	}
	editorReplaceLine(command);
	return editorSubmit(1, '\n');
}

/** --- Navigation & View Handlers --- */

/**
 * @brief Submit the previous-page command while retaining typed input.
 */
int pgup_handler(int, int) { return submitHotkey("PgUp", true); }

/**
 * @brief Submit the next-page command while retaining typed input.
 */
int pgdn_handler(int, int) { return submitHotkey("PgDn", true); }

/**
 * @brief Submit the command that switches the list display mode.
 */
int toggleList_handler(int, int) { return submitHotkey("~", true); }

/** --- Action & Command Handlers --- */

/**
 * @brief Submit the pending selection for processing.
 */
int proc_handler(int, int) { return submitHotkey("P", true); }

/**
 * @brief Submit the command that clears staged selections.
 */
int clr_handler(int, int) { return submitHotkey("clr", true); }

/**
 * @brief Request a refresh of the current list.
 */
int refresh_handler(int, int) { return submitHotkey("R", false); }

/**
 * @brief Submit the command that opens the filter prompt.
 */
int filter_handler(int, int) { return submitHotkey("/", false); }

/**
 * @brief Toggle filename-only display while retaining the current input.
 */
int toggleFlno_handler(int, int) { return submitHotkey("*", true); }

/** --- Settings & State Handlers --- */

/**
 * @brief Submit the settings reset command.
 */
int reset_handler(int, int) { return submitHotkey("r", false); }

/** --- Global Utility Handlers --- */

/**
 * @brief Open help while retaining the unfinished input.
 */
int help_handler(int, int) { return submitHotkey("?", true); }

/**
 * @brief Submit Escape through the editor's normal command path.
 */
int exit_handler(int, int) { return submitHotkey("\x1b", false); }

/**
 * @brief Keybindings for the main File Selection interface.
 *
 * Binds Page Up/Page Down (navigation), `*` (toggle file-number display),
 * `/` (filter), `P` (process), `C` (clear), `R` (refresh), `~` (toggle
 * list view), Esc (exit), and `?` (help).
 */
void setup_custom_keybindingsForSelect(void) {
	// Navigation
	editorBindKeySequence("\033[5~", pgup_handler);
	editorBindKeySequence("\033[6~", pgdn_handler);

	// Commands
	editorBindKeySequence("*", toggleFlno_handler);
	editorBindKeySequence("/", filter_handler);
	editorBindKeySequence("P", proc_handler);
	editorBindKeySequence("C", clr_handler);
	editorBindKeySequence("R", refresh_handler);
	editorBindKeySequence("~", toggleList_handler);
	editorBindKeySequence("\033", exit_handler);
	editorBindKeySequence("?", help_handler);
}

/**
 * @brief Keybindings for the Settings Editor.
 */
void setup_custom_keybindingsForSettingsEditor(void) {
	editorBindKeySequence("r", reset_handler);
	editorBindKeySequence("?", help_handler);
	editorBindKeySequence("\033", exit_handler);
}

/**
 * @brief Keybindings for the Search Prompts.
 */
void setup_custom_keybindingsForSearches(void) {
	editorBindKeySequence("\033[5~", editorPreviousHistory);
	editorBindKeySequence("\033[6~", editorNextHistory);

	editorBindKeySequence("?", help_handler);
	editorBindKeySequence("\033", exit_handler);
}

/**
 * @brief Restores all bindings used in the Selection UI to defaults.
 */
static void restoreInsertKeys(std::string_view keys) {
	for (unsigned char key : keys) {
		editorBindKey(key, editorInsertKey);
	}
}

/**
 * @brief Restore history navigation and ordinary character insertion after selection.
 */
void reset_custom_keybindingsForSelect() {
	editorBindKeySequence("\033[5~", editorPreviousHistory);
	editorBindKeySequence("\033[6~", editorNextHistory);

	reset_custom_keybindingsForRm();
}

/**
 * @brief Restore text insertion for keys reserved by the selection screen.
 */
void reset_custom_keybindingsForCpMvWrite2Usb() {
	restoreInsertKeys("*/PRC~");
}

/**
 * @brief Release selection and search shortcuts before the removal prompt.
 */
void reset_custom_keybindingsForRm() {
	restoreInsertKeys("*/PCR~");
	reset_custom_keybindingsForSearches();
}

/**
 * @brief Restore ordinary input for reset and help keys after settings editing.
 */
void reset_custom_keybindingsForSettingsEditor() {
	editorBindKey('r', editorInsertKey);
	reset_custom_keybindingsForSearches();
}

/**
 * @brief Restore question-mark insertion and the standard Escape handler.
 */
void reset_custom_keybindingsForSearches() {
	editorBindKey('?', editorInsertKey);
	editorBindKeySequence("\033", exit_handler);
}

/**
 * @brief Retains pending editor input across prompt redraws and restoration.
 */
namespace RetainAndRestoreLineEditorBuffer {
	std::string g_editorPendingText = "";
	static int pendingCursor = -1;

	void stashCompletionInput() {
		g_editorPendingText = editorCopyText(0, editorBufferEnd);
		pendingCursor = editorCursor;
	}

	void clearPendingInput() {
		g_editorPendingText.clear();
		pendingCursor = -1;
	}
} // namespace RetainAndRestoreLineEditorBuffer

/**
 * @brief Clears retained editor input on scope exit.
 *
 * Prevents pending text from leaking into subsequent input sessions.
 */
PendingLineEditorTextClearGuard::~PendingLineEditorTextClearGuard() {
	RetainAndRestoreLineEditorBuffer::clearPendingInput();
}

/**
 * @brief Dummy function to intercept and disable specific keypresses in the line editor.
 * @return Always 0.
 */
int ignoreEditorKeybinding(int, int) { return 0; }

/**
 * @brief Insert the saved text at startup and consume it once.
 */
static void insertPendingText() {
	using namespace RetainAndRestoreLineEditorBuffer;
	editorInsertText(g_editorPendingText);
	editorCursor = pendingCursor < 0 ? editorBufferEnd : std::clamp(pendingCursor, 0, editorBufferEnd);
	clearPendingInput();
}

/**
 * @brief Clear any prior startup hook and restore retained text on the next completion prompt.
 */
void prepareCompletionInputRestore() {
	using namespace RetainAndRestoreLineEditorBuffer;
	editorStartupHook = nullptr;
	if (!g_editorPendingText.empty()) {
		editorStartupHook = [] {
			if (!g_editorPendingText.empty()) {
				insertPendingText();
			}
			return 0;
		};
	}
}

/**
 * @brief Arms a one-shot line editor startup hook that restores stashed input.
 *
 * If @c RetainAndRestoreLineEditorBuffer::g_editorPendingText is non-empty,
 * installs an @c editorStartupHook that re-inserts it into the buffer before
 * the next prompt is displayed, restores the saved cursor (or the end for ordinary stashes),
 * then clears both the stash and the hook so the text is restored exactly once.
 * If the stash is empty, the function does nothing.
 *
 * Call immediately before @c editLine(). Unlike @c restoreLineEditorBuffer(),
 * it does not rebind any keys, so prompts that disable Tab completion and
 * Ctrl+L keep that behavior.
 *
 * @note The stash is filled by @c pgup_handler and @c pgdn_handler, and is
 *       cleared by @c LineEditorKeybindingGuard on scope exit.
 *
 * @see RetainAndRestoreLineEditorBuffer::g_editorPendingText
 * @see restoreLineEditorBuffer()
 */
void armPendingInputRestore() {
	if (RetainAndRestoreLineEditorBuffer::g_editorPendingText.empty()) {
		return;
	}
	editorStartupHook = []() -> int {
		insertPendingText();
		editorStartupHook = nullptr;   // one-shot
		return 0;
	};
}
