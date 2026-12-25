// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file confirmation.cppm
 * @brief Application-specific line editor keybindings and confirmation mode.
 */

export module isocmd.frontend.common.editor.bindings.confirmation;

export {
	/**
	 * Line Editor Interface & UI Customization
	 * High-level wrapper functions for the line editor interactive prompt.
	 */

	/**
	 * @brief Reinstate the normal editor completion and navigation bindings.
	 */
	void restoreLineEditor();

	/**
	 * @brief Disable completion and history navigation during a confirmation prompt.
	 */
	void disableLineEditorForConfirmation();
}
