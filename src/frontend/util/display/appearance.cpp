// SPDX-License-Identifier: GPL-3.0-or-later

/** @file appearance.cpp
 * @brief Apply configured frontend palette settings.
 */
module isocmd.frontend.util.display.appearance;

import std;
import isocmd.frontend.util.display.themes;

/** @brief Apply all appearance preferences or a single selected key. */
void applyAppearanceSettings(const std::map<std::string, std::string>& cache, const std::string& onlyKey) {
	auto value = [&](const char* key) -> const std::string* {
		if (!onlyKey.empty() && onlyKey != key) {
			return nullptr;
		}
		auto it = cache.find(key);
		return it == cache.end() ? nullptr : &it->second;
	};
	if (auto v = value("skin")) {
		skin = *v;
		color = updateSkinColor();
	}
	if (auto v = value("theme")) {
		globalTheme = *v;
	}
	if (auto v = value("base")) {
		UI::Palette::defaultColor = *v;
		UI::Palette::updateDefaultColors();
	}
}
