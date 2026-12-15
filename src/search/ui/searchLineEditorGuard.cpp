// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file searchLineEditorGuard.cpp
 * @brief Temporary editor settings for search prompts.
 */

// Restores line-editor session state when a directory-search prompt ends.

module isocmd.search.ui.search;

import isocmd.input.lineEditor.lineEditor;
import isocmd.input.lineEditor.promptCompletion;

/**
 * @brief Saves the current line-editor completion hook for later restoration.
 */
SearchLineEditorGuard::SearchLineEditorGuard()
	: oldCompletion_(editorCompletionHook) {}

/**
 * @brief Restores line-editor state when leaving the directory-search prompt.
 *
 * Restores the saved completion hook, disables Tab completion, and restores
 * the form-feed key binding. Clears editor history, resets pagination, and
 * removes search-specific keybindings.
 */
SearchLineEditorGuard::~SearchLineEditorGuard() {

	editorCompletionHook = oldCompletion_;
	editorBindKey('\t', ignoreEditorKeybinding);
	editorBindKey('\f', editorInsertKey);
	editorClearHistory();
	resetLineEditorPagination();
	reset_custom_keybindingsForSearches();

}
