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

int pgup_handler(int, int) { return submitHotkey("PgUp", true); }

int pgdn_handler(int, int) { return submitHotkey("PgDn", true); }

int toggleList_handler(int, int) { return submitHotkey("~", true); }

/** --- Action & Command Handlers --- */

int proc_handler(int, int) { return submitHotkey("P", true); }

int clr_handler(int, int) { return submitHotkey("clr", true); }

int refresh_handler(int, int) { return submitHotkey("R", false); }

int filter_handler(int, int) { return submitHotkey("/", false); }

int toggleFlno_handler(int, int) { return submitHotkey("*", true); }

/** --- Settings & State Handlers --- */

int reset_handler(int, int) { return submitHotkey("r", false); }

/** --- Global Utility Handlers --- */

int help_handler(int, int) { return submitHotkey("?", true); }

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

void setup_custom_keybindingsForSettingsEditor(void) {
	editorBindKeySequence("r", reset_handler);
	editorBindKeySequence("?", help_handler);
	editorBindKeySequence("\033", exit_handler);
}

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

void reset_custom_keybindingsForSelect() {
	editorBindKeySequence("\033[5~", editorPreviousHistory);
	editorBindKeySequence("\033[6~", editorNextHistory);

	reset_custom_keybindingsForRm();
}

void reset_custom_keybindingsForCpMvWrite2Usb() {
	restoreInsertKeys("*/PRC~");
}

void reset_custom_keybindingsForRm() {
	restoreInsertKeys("*/PCR~");
	reset_custom_keybindingsForSearches();
}

void reset_custom_keybindingsForSettingsEditor() {
	editorBindKey('r', editorInsertKey);
	reset_custom_keybindingsForSearches();
}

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

/** @brief Do not replace an unrelated startup hook when there is no pending input. */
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
