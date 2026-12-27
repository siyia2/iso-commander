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

/** @brief Render a configuration persistence diagnostic. */
std::string formatConfigDiagnostic(const ConfigDiagnostic& record) {
	auto [label, accent, warning, error, reset, path, highlight, data, str] = resolveOptionsTheme();
	std::string message;
	switch (record.error) {
		case ConfigError::AccessFailed:
			appendText(message, {"\n", error, "Error: Unable to access configuration file: ",
				warning, "'", terminalText(record.path), "'", error, ".\033[J\n", reset});
			break;
	}
	return message;
}
