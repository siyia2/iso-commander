// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file inputHandling.cpp
 * @brief Application prompt handling and confirmation key bindings.
 */

module isocmd.common.input.lineEditor.inputHandling;

import isocmd.common.input.lineEditor.lineEditor;
import isocmd.common.input.lineEditor.keybindings;
import isocmd.common.input.lineEditor.completion;

/**
 * @brief Installs the custom completion display hook and restores history navigation keybindings.
 *
 * Sets @c editorCompletionDisplayHook to @c displayCompletionMatches,
 * clears @c editorCompletionHook, and rebinds the Up/Down arrows and
 * Page Up/Page Down to history navigation.
 *
 * @note Ctrl+L (@c '\\f') and Tab (@c '\\t') are bound to
 *       @c ignoreEditorKeybinding here, i.e. they are disabled. Use
 *       @c restoreLineEditorBuffer to bind them to @c clearScreenAndBuffer and
 *       @c completePrompt for prompts that support completion.
 */
void restoreLineEditor() {
	editorCompletionDisplayHook = displayCompletionMatches;
	editorCompletionHook = nullptr;
	editorBindKeySequence("\033[A", editorPreviousHistory);
	editorBindKeySequence("\033[B", editorNextHistory);
	editorBindKeySequence("\033[5~", editorPreviousHistory);
	editorBindKeySequence("\033[6~", editorNextHistory);
	editorBindKey('\f', ignoreEditorKeybinding);
	editorBindKey('\t', ignoreEditorKeybinding);
}

/**
 * @brief Disables standard completion and history navigation for confirmation prompts.
 */
void disableLineEditorForConfirmation() {
	editorBindKey('\f', ignoreEditorKeybinding);
	editorBindKey('\t', ignoreEditorKeybinding);
	editorBindKeySequence("\033[A", ignoreEditorKeybinding);
	editorBindKeySequence("\033[B", ignoreEditorKeybinding);
	editorBindKeySequence("\033[5~", ignoreEditorKeybinding);
	editorBindKeySequence("\033[6~", ignoreEditorKeybinding);
}
