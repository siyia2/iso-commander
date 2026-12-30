// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file guards.cppm
 * @brief RAII guards for selection keybindings and ISO list state.
 */

export module isocmd.frontend.tui.selection.guards;

import std;

export {
	/**
	 * Scope guards restore selection keybindings and UI flags on exit.
	 */

	/**
	 * @brief Installs selection keybindings and restores them automatically on exit.
	 * Also clears pending prompt text so it cannot leak into another screen.
	 * Call restore() after a sub-mode replaces the keybindings.
	 */
	class LineEditorKeybindingGuard {
	public:
		/**
		 * @brief Installs the custom line-editor keybindings used during selection.
		 */
		LineEditorKeybindingGuard();

		/**
		 * @brief Resets selection keybindings and clears retained pending editor text.
		 */
		~LineEditorKeybindingGuard();

		/**
		 * @brief Re-establish custom keybindings after a sub-mode overrode them.
		 */
		void restore();

		/**
		 * @brief Disallow copy construction of this LineEditorKeybindingGuard instance.
		 */
		LineEditorKeybindingGuard(const LineEditorKeybindingGuard&) = delete;

		/**
		 * @brief Disallow copy assignment of this LineEditorKeybindingGuard instance.
		 */
		LineEditorKeybindingGuard& operator=(const LineEditorKeybindingGuard&) = delete;
	};

	/**
	 * @brief Restores the ISO-list flag on exit except during unmount.
	 * The unmount check runs at destruction time. Always clear the filtering
	 * indicator so the "Filtering locked during sync" message cannot remain stuck.
	 */
	class IsoListStateGuard {
	public:
		/**
		 * @brief Saves the current ISO-list state and binds the session flags.
		 */
		IsoListStateGuard(std::atomic<bool>& isAtISOList,
			std::atomic<bool>& filteringIndicator,
			const std::function<bool()>& isUnmountCheck)
			: isAtISOList_(isAtISOList),
			  filteringIndicator_(filteringIndicator),
			  wasAtList_(isAtISOList.load(std::memory_order_acquire)),
			  isUnmountCheck_(isUnmountCheck) {}

		/**
		 * @brief Restores the previous ISO-list state unless the unmount check succeeds.
		 */
		~IsoListStateGuard();

		/**
		 * @brief Disallow copy construction of this IsoListStateGuard instance.
		 */
		IsoListStateGuard(const IsoListStateGuard&) = delete;

		/**
		 * @brief Disallow copy assignment of this IsoListStateGuard instance.
		 */
		IsoListStateGuard& operator=(const IsoListStateGuard&) = delete;

	private:
		std::atomic<bool>& isAtISOList_;
		std::atomic<bool>& filteringIndicator_;
		bool wasAtList_;
		std::function<bool()> isUnmountCheck_;
	};
}
