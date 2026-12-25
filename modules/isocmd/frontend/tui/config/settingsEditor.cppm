// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file settingsEditor.cppm
 * @brief Interactive configuration editor.
 */

export module isocmd.frontend.tui.config.settingsEditor;

import std;

/** @brief Run the settings list and batch editing workflow. */
export void interactiveConfigEditor(const std::string& configPath);
