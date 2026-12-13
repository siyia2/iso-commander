// SPDX-License-Identifier: GPL-3.0-or-later

module isocmd.input.lineEditor.editorGuards;

import std;
import isocmd.input.lineEditor.lineEditor;
import isocmd.input.lineEditor.inputHandling;
import isocmd.input.lineEditor.promptCompletion;

EditorFormFeedGuard::~EditorFormFeedGuard() {

	editorBindKey('\f', ignoreEditorKeybinding);

}

EditorKeyBindGuard::~EditorKeyBindGuard() {

	editorBindKey('\f', ignoreEditorKeybinding);
	editorBindKey('\t', ignoreEditorKeybinding);
	editorBindKeySequence("\033", exit_handler);

}

EditorCompletionModeGuard::EditorCompletionModeGuard() : saved(RetainAndRestoreLineEditorBuffer::g_editorCompletionMode) {}

EditorCompletionModeGuard::~EditorCompletionModeGuard() {

	RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = saved;

}

EditorStartupHookGuard::~EditorStartupHookGuard() {

	editorStartupHook = nullptr;

}

