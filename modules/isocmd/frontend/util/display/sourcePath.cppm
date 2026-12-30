// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file sourcePath.cppm
 * @brief Source path labels shared by file, mount and conversion operations.
 */

export module isocmd.frontend.util.display.sourcePath;

import std;
import isocmd.backend.config.display;
import isocmd.backend.text.strings;

/** @brief Show the filename alone or the full source path according to the display setting. */
export inline std::string buildDisplaySrc(std::string_view srcDir, std::string_view srcFile) {
	if (!displayConfig::toggleNamesOnly) {
		std::string s;
		s.reserve(srcDir.size() + srcFile.size() + 1);
		appendText(s, {srcDir, "/", srcFile});
		return terminalText(s);
	}
	return terminalText(srcFile);
}
