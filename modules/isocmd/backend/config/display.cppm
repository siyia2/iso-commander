// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file display.cppm
 * @brief Display preferences for lists and operation results.
 */

export module isocmd.backend.config.display;

import std;

export {
	namespace GlobalState {
		/** @brief Configurable number of entries displayed per page. */
		inline std::size_t ITEMS_PER_PAGE = 25;
	} // namespace GlobalState

	/**
	 * @brief Select full or compact lists and control filename-only display.
	 * @details Namespace containing global toggles that control the verbosity and
	 * detail level of various list-based operations within the UI.
	 */
	inline namespace displayConfig {
		/**
		 * @brief Toggle to show the full list during mount operations.
		 */
		inline bool toggleFullListMount = false;

		/**
		 * @brief Toggle to show the full list during unmount operations.
		 */
		inline bool toggleFullListUmount = true;

		/**
		 * @brief Toggle to show the full list during file operations (Cp/Mv/Rm).
		 */
		inline bool toggleFullListCpMvRm = true;

		/**
		 * @brief Toggle to show the full list during write operations.
		 */
		inline bool toggleFullListWrite2usb = false;

		/**
		 * @brief Toggle to show the full list during image conversion.
		 */
		inline bool toggleFullListConvert2iso = false;

		/**
		 * @brief Toggle to display only filenames, hiding full directory paths.
		 */
		inline bool toggleNamesOnly = false;
	} // namespace displayConfig
}
