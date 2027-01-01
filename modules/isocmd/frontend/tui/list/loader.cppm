// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file loader.cppm
 * @brief Loading of ISO, mounted image and conversion lists.
 */

export module isocmd.frontend.tui.list.loader;

import std;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.infra.refreshState;

import isocmd.frontend.tui.list.print;

export {
	/**
	 * @brief Reload the database when dirty and render the current ISO view.
	 */
	bool loadAndDisplayIso(const std::shared_ptr<RefreshState>& state, bool allowDirtyReload = false);

	/**
	 * @brief Update the mounted directory snapshot and render its selection.
	 */
	bool loadAndDisplayMountedISOs(std::vector<std::string>& dirs, const std::shared_ptr<RefreshState>& state);

	/**
	 * @brief Restore unfiltered images from cache and sort when requested.
	 */
	void loadAndDisplayImageFiles(std::vector<std::string>& files, ImageFormat kind,
		bool& needsSorting, bool filtered, bool list, const PrintListContext& context);
}
