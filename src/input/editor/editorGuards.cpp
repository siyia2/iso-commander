// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.input.editor.lineEditor;
import isocmd.input.inputHandling;
import isocmd.input.editor.promptCompletion;
import isocmd.input.editor.editorGuards;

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

