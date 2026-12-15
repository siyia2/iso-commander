// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file editorGuards.cpp
 * @brief Scoped changes to editor hooks and key bindings.
 */

module isocmd.input.lineEditor.editorGuards;

import std;
import isocmd.input.lineEditor.lineEditor;
import isocmd.input.lineEditor.promptCompletion;

/**
 * @brief Restore the inactive form-feed binding when the prompt exits.
 */
EditorFormFeedGuard::~EditorFormFeedGuard() {

	editorBindKey('\f', ignoreEditorKeybinding);

}

/**
 * @brief Restore the selection bindings for form feed, Tab and Escape.
 */
EditorKeyBindGuard::~EditorKeyBindGuard() {

	editorBindKey('\f', ignoreEditorKeybinding);
	editorBindKey('\t', ignoreEditorKeybinding);
	editorBindKeySequence("\033", exit_handler);

}

/**
 * @brief Save the current completion mode for restoration on scope exit.
 */
EditorCompletionModeGuard::EditorCompletionModeGuard() : saved(RetainAndRestoreLineEditorBuffer::g_editorCompletionMode) {}

/**
 * @brief Restore the completion mode saved on entry.
 */
EditorCompletionModeGuard::~EditorCompletionModeGuard() {

	RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = saved;

}

/**
 * @brief Clear the temporary editor startup callback.
 */
EditorStartupHookGuard::~EditorStartupHookGuard() {

	editorStartupHook = nullptr;

}

