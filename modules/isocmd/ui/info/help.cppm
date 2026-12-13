// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.ui.info.help;

export {
void helpSelections(bool& isAtISOListForHelp, const bool& isUnmount, const bool& isMount);
void helpSettingsEditor();
void helpSearches(bool isCpMv, bool importISO, bool isCopy = true);
void helpMappings();
}
