// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file printList.cppm
 * @brief List rendering context and pagination options.
 */

export module isocmd.ui.display.printList;

import std;
import isocmd.ui.display.stringListView;
import isocmd.infra.sharedRefreshState;

export {

	/**
	 * @brief Holds the state and options required for printList.
	 */
	struct PrintListContext {
		std::vector<std::string>& pendingIndices;
		bool& hasPendingSelection;
		std::size_t& currentPage;
		std::shared_ptr<RefreshState> state;

		bool clearFirst = true;
		bool showPendingIndices = true;
		bool showSourceIndices = true;

		std::size_t displayIndexOffset = 0;
		bool unpaginated = false;
	};

	/**
	 * @brief Renders one page of an ISO, image, or mounted-ISO list to the terminal.
	 *
	 * @param items List entries to render.
	 * @param listType Type of list being rendered.
	 * @param listSubType Subtype used to configure row formatting.
	 * @param ctx Rendering state and display options.
	 */
	void printList(const StringListView& items,
		const std::string& listType,
		const std::string& listSubType,
		const PrintListContext& ctx);

}
