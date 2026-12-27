// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file hotkeys.cppm
 * @brief Editor shortcuts, key registration and pending input restoration.
 */

export module isocmd.frontend.util.editor.bindings.hotkeys;

import std;

export {
	/**
	 * Keybinding utility functions
	 */
	/**
	 * @brief Dummy function to intercept and disable specific keypresses in the line editor.
	 */
	int ignoreEditorKeybinding(int count, int key);

	/**
	 * @brief Global state management for line-editor buffer persistence during completion cycles.
	 *
	 * @namespace RetainAndRestoreLineEditorBuffer
	 */
	namespace RetainAndRestoreLineEditorBuffer {
		/**
		 * @brief Mode flag to determine if completion text should be persisted across line-editor calls.
		 */
		inline int g_editorCompletionMode = 0;

		/**
		 * @brief Storage for the completed line text to be restored after a reset.
		 */
		extern std::string g_editorPendingText;

		/** @brief Retain the current text and cursor for a completion redraw. */
		void stashCompletionInput();

		/** @brief Discard retained text and its cursor. */
		void clearPendingInput();
	} // namespace RetainAndRestoreLineEditorBuffer

	/**
	 * @brief Clears pending line-editor text when the guard goes out of scope.
	 */
	struct PendingLineEditorTextClearGuard {
		/**
		 * @brief Clears retained editor input on scope exit.
		 */
		~PendingLineEditorTextClearGuard();
	};

	/**
	 * @brief Replace the startup hook with pending input restoration for a completion prompt.
	 */
	void prepareCompletionInputRestore();

	/**
	 * Arms a one-shot line editor startup hook that restores stashed input
	 */
	/**
	 * @brief Arrange to recover input retained across a prompt redraw.
	 */
	void armPendingInputRestore();

	/**
	 * Exit Handler
	 */
	/**
	 * @brief Submit Escape through the editor's normal command path.
	 */
	int exit_handler(int, int);
	/**
	 * Help Handler
	 */
	/**
	 * @brief Open help while retaining the unfinished input.
	 */
	int help_handler(int, int);

	/**
	 * File Selection Mode
	 */
	/**
	 * @brief Keybindings for the main File Selection interface.
	 */
	void setup_custom_keybindingsForSelect(void);

	/**
	 * @brief Restore history navigation and ordinary character insertion after selection.
	 */
	void reset_custom_keybindingsForSelect(void);

	/**
	 * Settings Editor Mode
	 */
	/**
	 * @brief Keybindings for the Settings Editor.
	 */
	void setup_custom_keybindingsForSettingsEditor(void);

	/**
	 * @brief Restore ordinary input for reset and help keys after settings editing.
	 */
	void reset_custom_keybindingsForSettingsEditor(void);

	/**
	 * File Operations Mode (Cp/Mv/USB)
	 */
	/**
	 * @brief Restore text insertion for keys reserved by the selection screen.
	 */
	void reset_custom_keybindingsForCpMvWrite2Usb(void);
	/**
	 * File Operations Mode (RM)
	 */
	/**
	 * @brief Release selection and search shortcuts before the removal prompt.
	 */
	void reset_custom_keybindingsForRm(void);

	/**
	 * Search Prompts
	 */
	/**
	 * @brief Keybindings for the Search Prompts.
	 */
	void setup_custom_keybindingsForSearches(void);

	/**
	 * @brief Restore question-mark insertion and the standard Escape handler.
	 */
	void reset_custom_keybindingsForSearches(void);

	/**
	 * @brief Toggle filename-only display while retaining the current input.
	 */
	int toggleFlno_handler(int, int);

	/**
	 * @brief Submit the command that opens the filter prompt.
	 */
	int filter_handler(int, int);

	/**
	 * @brief Submit the pending selection for processing.
	 */
	int proc_handler(int, int);

	/**
	 * @brief Submit the command that clears staged selections.
	 */
	int clr_handler(int, int);

	/**
	 * @brief Request a refresh of the current list.
	 */
	int refresh_handler(int, int);

	/**
	 * @brief Submit the command that switches the list display mode.
	 */
	int toggleList_handler(int, int);

	/**
	 * @brief Submit the settings reset command.
	 */
	int reset_handler(int, int);

	/**
	 * @brief Submit the previous-page command while retaining typed input.
	 */
	int pgup_handler(int, int);

	/**
	 * @brief Submit the next-page command while retaining typed input.
	 */
	int pgdn_handler(int, int);
}
