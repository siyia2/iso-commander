// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file config.cpp
 * @brief Render configuration persistence errors.
 */

module isocmd.frontend.util.display.diagnostics;

import std;
import isocmd.backend.config.settings;
import isocmd.frontend.util.display.themes;
import isocmd.backend.text.strings;

std::string formatConfigDiagnostic(const ConfigDiagnostic& record) {
	const auto c = getTheme();
	std::string message;
	switch (record.error) {
		case ConfigError::AccessFailed:
			appendText(message, {"\n", c.failure, "Error: Unable to access configuration file: ",
				c.warning, "'", terminalText(record.path), "'", c.failure, ".\033[J\n", c.reset});
			break;
	}
	return message;
}
