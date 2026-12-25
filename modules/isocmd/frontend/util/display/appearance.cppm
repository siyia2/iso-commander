// SPDX-License-Identifier: GPL-3.0-or-later

/** @file appearance.cppm
 * @brief Apply configured frontend palette settings.
 */
export module isocmd.frontend.util.display.appearance;

import std;

/** @brief Apply all appearance preferences or a single selected key. */
export void applyAppearanceSettings(const std::map<std::string, std::string>& cache,
	const std::string& onlyKey = {});
