// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file promptRow.cpp
 * @brief Positioning and redrawing the active input row.
 */

module isocmd.ui.cli.promptRow;

import std;

/**
 * @brief Moves the cursor up one row, returns to column one and clears the row.
 */
void rewindToPromptRow() {

	std::cout << "\033[1A\r\033[K";

}
