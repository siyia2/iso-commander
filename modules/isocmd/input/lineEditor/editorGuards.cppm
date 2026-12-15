// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file editorGuards.cppm
 * @brief Scoped restoration of native editor callbacks and key bindings.
 */

export module isocmd.input.lineEditor.editorGuards;

import std;

export {
	/**
	 * @brief scope guard to restore the form feed key binding to @c ignoreEditorKeybinding.
	 *
	 * @struct EditorFormFeedGuard
	 *
	 * Use in functions that bind form feed but do not modify Tab to ensure scope integrity.
	 */
	struct EditorFormFeedGuard {
		/**
		 * @brief Restore the inactive form-feed binding when the prompt exits.
		 */
		~EditorFormFeedGuard();
	};

	/**
	 * @brief scope guard that restores the form feed and Tab bindings and rebinds Esc to
	 *
	 * @struct EditorKeyBindGuard
	 *        @c exit_handler, undoing the Esc hijack left by a completion list.
	 *
	 * Fires only when the guarded call returns, not on in-loop page turns.
	 */
	struct EditorKeyBindGuard {
		/**
		 * @brief Restore the selection bindings for form feed, Tab and Escape.
		 */
		~EditorKeyBindGuard();
	};

	/**
	 * @brief scope guard to preserve the state of @c g_editorCompletionMode.
	 *
	 * @struct EditorCompletionModeGuard
	 */
	struct EditorCompletionModeGuard {
		/**
		 * @brief Saved value of @c RetainAndRestoreLineEditorBuffer::g_editorCompletionMode
		 */
		int saved;

		/**
		 * @brief Save the current completion mode for restoration on scope exit.
		 */
		EditorCompletionModeGuard();

		/**
		 * @brief Restore the completion mode saved on entry.
		 */
		~EditorCompletionModeGuard();
	};

	/**
	 * @brief scope guard to clear @c editorStartupHook on scope exit.
	 *
	 * @struct EditorStartupHookGuard
	 *
	 * Prevents stale hooks from persisting into subsequent line-editor calls.
	 */
	struct EditorStartupHookGuard {
		/**
		 * @brief Clear the temporary editor startup callback.
		 */
		~EditorStartupHookGuard();
	};


}
