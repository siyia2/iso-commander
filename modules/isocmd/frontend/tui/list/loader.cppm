// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file loader.cppm
 * @brief Loading of ISO, mounted image and conversion lists.
 */

export module isocmd.frontend.tui.list.loader;

import std;
import isocmd.backend.infra.refreshState;
import isocmd.backend.selection.state;

import isocmd.frontend.tui.list.print;

export {
	/**
	 * @brief Reload the database when dirty and render the current ISO view.
	 */
	bool loadAndDisplayIso(const std::shared_ptr<RefreshState>& state);

	/**
	 * @brief Update the mounted directory snapshot and render its selection.
	 */
	bool loadAndDisplayMountedISOs(std::vector<std::string>& dirs, const std::shared_ptr<RefreshState>& state);

	/**
	 * @brief Restore unfiltered images from cache and sort when requested.
	 */
	void loadAndDisplayImageFiles(std::vector<std::string>& files, const std::string& key,
		bool& needsSorting, bool filtered, bool list, const PrintListContext& context, SelectionViewState& selection);
}
