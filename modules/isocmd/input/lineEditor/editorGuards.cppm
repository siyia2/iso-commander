// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.input.lineEditor.editorGuards;

import std;

export extern "C++" {
/**
 * @struct EditorFormFeedGuard
 * @brief scope guard to restore the '\f' key binding to @c ignoreEditorKeybinding.
 *
 * Use in functions that bind '\f' but do not modify '\t' to ensure scope integrity.
 */
struct EditorFormFeedGuard {
	~EditorFormFeedGuard();
};

/**
 * @struct EditorKeyBindGuard
 * @brief scope guard that restores the '\f' and '\t' bindings and rebinds Esc to
 *        @c exit_handler, undoing the Esc hijack left by a completion list.
 *
 * Fires only when the guarded call returns, not on in-loop page turns.
 */
struct EditorKeyBindGuard {
	~EditorKeyBindGuard();
};

/**
 * @struct EditorCompletionModeGuard
 * @brief scope guard to preserve the state of @c g_editorCompletionMode.
 */
struct EditorCompletionModeGuard {
	int saved; ///< Saved value of @c RetainAndRestoreLineEditorBuffer::g_editorCompletionMode
	EditorCompletionModeGuard();
	~EditorCompletionModeGuard();
};

/**
 * @struct EditorStartupHookGuard
 * @brief scope guard to clear @c editorStartupHook on scope exit.
 *
 * Prevents stale hooks from persisting into subsequent line-editor calls.
 */
struct EditorStartupHookGuard {
	~EditorStartupHookGuard();
};


} // extern "C++"
