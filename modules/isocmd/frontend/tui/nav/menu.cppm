// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file menu.cppm
 * @brief Interactive menu entry points and background refresh hooks.
 */

export module isocmd.frontend.tui.nav.menu;

import std;
import isocmd.backend.infra.refreshState;

export {
	/**
	 * @brief Binds the native editor's event hook to one interactive refresh session.
	 * Construct and destroy on the editor thread, with the session still alive.
	 */
	class RefreshHookScope {
	public:
		/**
		 * @brief Install the refresh callback for the active menu.
		 */
		explicit RefreshHookScope(const std::shared_ptr<RefreshState>& state);

		/**
		 * @brief Restore the editor hook that preceded this menu.
		 */
		~RefreshHookScope();

		/**
		 * @brief Disallow copy construction of this RefreshHookScope instance.
		 */
		RefreshHookScope(const RefreshHookScope&) = delete;

		/**
		 * @brief Disallow copy assignment of this RefreshHookScope instance.
		 */
		RefreshHookScope& operator=(const RefreshHookScope&) = delete;
	private:
		std::shared_ptr<RefreshState> state_;
		const std::shared_ptr<RefreshState>* previousState_;
		int (*previousHook_)();
	};


	/**
	 * USER INTERFACE & NAVIGATION
	 * Functions responsible for rendering the visual state and managing submenus.
	 */

	/**
	 * Visual decorative elements
	 */
	/**
	 * @brief Renders the multi-colored ASCII art banner to the terminal.
	 */
	void printAsciiLogo();

	/**
	 * @brief Prints the primary application menu options.
	 */
	void printMenu();

	/**
	 * Primary navigation logic for the ISO list and scanning
	 */
	/**
	 * @brief Display the available operations for ISO images.
	 */
	void showIsoManagementMenu(
		std::shared_ptr<RefreshState> state,
		std::vector<std::thread>& backgroundThreads
	);

	/**
	 * Secondary navigation logic for settings and global status
	 */
	/**
	 * @brief Display the supported source formats for conversion to ISO.
	 */
	void showConversionMenu(
		std::shared_ptr<RefreshState> state
	);

	/**
	 * ASYNCHRONOUS UI MONITORING
	 * Threaded workers that manage temporary UI states like status messages.
	 */

	/**
	 * Clears the status bar after a timeout if the user is in the Main view
	 */
	/**
	 * @brief Threaded worker that requests a status-message clear/redraw after a delay.
	 */
	void clearMessageAfterTimeoutInMain(
		int timeoutSeconds,
		std::shared_ptr<RefreshState> state,
		std::atomic<bool>& messageActive,
		std::atomic<bool>& stopMessage
	);

	/**
	 * Dedicated monitor thread to react to message clear signals
	 */
	/**
	 * @brief Observes background task completion and requests an asynchronous UI refresh.
	 */
	void monitorAndClearMessage(
		std::shared_ptr<RefreshState> state,
		std::atomic<bool>& messageActive,
		std::atomic<bool>& stopSignal
	);
}
