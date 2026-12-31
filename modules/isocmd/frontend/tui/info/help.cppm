// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file help.cppm
 * @brief Interactive help screens and keyboard shortcuts.
 */

export module isocmd.frontend.tui.info.help;

export {
	/**
	 * @brief Displays an interactive help guide detailing how to select and filter items within lists.
	 */
	void helpSelections(bool& isAtISOListForHelp, const bool& isUnmount, const bool& isMount);

	/**
	 * @brief Displays a help guide for the settings editor.
	 */
	void helpSettingsEditor(bool insideCategories);

	/**
	 * @brief Display search or destination entry help for the active operation.
	 */
	void helpSearches(bool isCpMv, bool importISO, bool isCopy = true);

	/**
	 * @brief Displays a help guide for ISO-to-Device mappings (write2usb).
	 */
	void helpMappings();
}
