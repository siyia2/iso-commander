// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.ui.cli.promptRow;

import std;

export extern "C++" {

// Enter and hotkeys finish one row below the fixed-row prompt.
// Rewind once when replacing the prompt without redrawing the list.
void rewindToPromptRow();

} // extern "C++"
