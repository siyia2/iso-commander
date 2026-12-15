// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file promptRow.cppm
 * @brief Prompt row positioning and redraw helpers.
 */

export module isocmd.ui.cli.promptRow;

import std;

export {

	// Enter and hotkeys finish one row below the fixed-row prompt.
	// Rewind once when replacing the prompt without redrawing the list.
	/**
	 * @brief Moves the cursor up one row, returns to column one and clears the row.
	 */
	void rewindToPromptRow();

}
