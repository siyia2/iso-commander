// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file completion.cppm
 * @brief Path completion, candidate display and completion key bindings.
 */

export module isocmd.frontend.util.editor.bindings.completion;

import std;
import isocmd.backend.write2usb.state.task;

export {
	/**
	 * Native C++ prompt callbacks.
	 * Bridge function for line-editor tab-completion
	 */
	/**
	 * @brief Offer search commands that start with the typed prefix.
	 */
	std::vector<std::string> completeSpecialCommands(std::string_view text, int start, int end);

	/**
	 * Callback invoked by the line editor for context-aware completions
	 */
	/**
	 * @brief Suggest source indices or USB targets for the mapping at the cursor.
	 */
	std::vector<std::string> completeUsbMapping(std::string_view text, int start, int end);

	/**
	 * @brief Tab handler for mapping prompts, where consecutive presses continue completion.
	 */
	int completeMappingPrompt(int count, int key);

	/**
	 * @brief Clear the display and the current line editor input.
	 */
	int clearScreenAndBuffer(int count, int key);

	/**
	 * @brief Clears the screen and dismisses any visible completion list.
	 *
	 * Drops the saved completion-repaint snapshot first, then delegates to
	 * @c clearScreenAndBuffer. Use it (instead of @c clearScreenAndBuffer)
	 * wherever a visible completion list must disappear while a body-repaint hook
	 * (@c SettingsEditorRepaint::g_fn) is active: otherwise the hook's call to
	 * @c repaintCompletionListing() would redraw the list that is being dismissed.
	 *
	 * Bound to <kbd>Esc</kbd> while a completion list is shown, and to
	 * <kbd>Ctrl+L</kbd> on the Settings Editor's value prompt. The search prompt
	 * keeps @c clearScreenAndBuffer on <kbd>Ctrl+L</kbd>.
	 */
	int dismissCompletionListAndClearScreen(int count, int key);

	/**
	 * C++ DATA STRUCTURES
	 */


	/**
	 * @brief Encapsulates datasets required for tab-completion.
	 *
	 * @struct CompleterData
	 */
	struct CompleterData {
		/**
		 * @brief Pointer to the processed list of ISO images.
		 */
		const std::vector<IsoInfo>* sortedIsos;

		/**
		 * @brief Pointer to the list of available USB device paths.
		 */
		const std::vector<std::string>* usbDevices;
	};

	/**
	 * @brief Global access point for the completion data used by the line-editor callback.
	 */
	extern CompleterData g_completerData;

	/**
	 * @brief Active candidate list for Settings Editor value completion.
	 *
	 * Populated by the Settings Editor (see @c editSetting) immediately before a
	 * value-entry @c editLineWithResize call and cleared afterwards. When non-null
	 * and non-empty, @c completeSettingValue consumes it as the match
	 * source. Using a pointer keeps switching per setting cheap.
	 */
	inline const std::vector<std::string>* g_activeSettingValues;

	/**
	 * @brief Completion entry point for Settings Editor value prompts.
	 *
	 * Sets @c editorCompletionHandled and a single-space append character,
	 * then delegates to @c editorCompletionMatches over @c g_activeSettingValues.
	 * Returns an empty vector (leaving the line editor's default completion in place) when the
	 * active list is null or empty.
	 *
	 * @param text  The partial value text.
	 * @param start Start index in the line buffer (unused).
	 * @param end   End index in the line buffer (unused).
	 * @return Vector of matches (empty if no match).
	 */
	std::vector<std::string> completeSettingValue(std::string_view text, int start, int end);

	/**
	 * @brief Body-repaint hook for the Settings Editor's line editor prompts.
	 *
	 * @namespace SettingsEditorRepaint
	 *
	 * The completion subsystem's <kbd>Esc</kbd> / <kbd>Ctrl+L</kbd> path
	 * (@c clearScreenAndBuffer, reached through @c dismissCompletionListAndClearScreen)
	 * normally only clears the terminal and redraws the line editor prompt line. On
	 * the Settings Editor screens that is not enough: the header, current value,
	 * description and navigation footer are printed by the editor's own draw
	 * lambdas (passed to @c editLineWithRepaint, which also forwards them to
	 * @c editLineWithResize as the resize repaint callback), so a bare clear would
	 * leave only the "Value …" prompt visible after dismissing a Tab completion
	 * list.
	 *
	 * While a @c editLineWithRepaint call in the Settings Editor is active, the
	 * draw lambda that was supplied as its repaint callback is stored in
	 * @c g_fn. @c clearScreenAndBuffer consults it before clearing and — when
	 * set — uses it to repaint the whole screen body instead of just clearing.
	 *
	 * The hook is installed and removed around each Settings Editor prompt by
	 * @c editLineWithRepaint (settingsEditor.cpp), so it is only ever live on
	 * those screens. The callback and accessors are defined once in completion.cpp.
	 *
	 * @par Repaint callback contract
	 * The stored callback is the same one the resize watcher runs, so it must end
	 * ONE LINE SHORT of the prompt's input line (the caller of the hook prints the
	 * final '\n'). If it repaints the completion listing, it must first step onto
	 * the input line and back (see @c repaintCompletionListing). Because
	 * @c clearScreenAndBuffer clears the listing snapshot only after the hook
	 * returns, handlers that mean to dismiss a visible list must clear the
	 * snapshot first (@c dismissCompletionListAndClearScreen).
	 */
	namespace SettingsEditorRepaint {
		/**
		 * @brief Active body-repaint callback; empty when no editor prompt is live.
		 */
		extern std::function<void()> g_fn;

		/**
		 * @brief Installs (or, with an empty function, clears) the hook.
		 */
		void set(std::function<void()> fn);

		/**
		 * @brief Returns the active hook; empty when none is installed.
		 */
		const std::function<void()>& get();
	} // namespace SettingsEditorRepaint

	/**
	 * @brief Complete the current token or list candidates on a repeated Tab.
	 * @param ignore Unused numeric argument.
	 * @param invoking_key Unused key code.
	 */
	int completePrompt(int ignore, int invoking_key);

	/**
	 * @brief Bind Ctrl+L and Tab and arm pending text restoration for the next prompt.
	 */
	void restoreLineEditorBuffer();

	/**
	 * PROMPT COMPLETION SUBSYSTEM
	 * Declarations for the pagination, settings-value completion, and completion
	 * listing functions implemented in completion.cpp.
	 */

	/**
	 * The completion-list pagination state and repaint snapshot are reset by
	 * resetLineEditorPagination().
	 */

	/**
	 * @brief Repaints the last displayed completion listing after a terminal resize,
	 *        or clears the saved snapshot if the input buffer has changed.
	 *
	 * The listing saves/restores an absolute cursor position (ESC[s / ESC[u), so
	 * call this with the cursor ON the prompt's input line. Repaint callbacks that
	 * end one line short of it (as the resize watcher requires) must step down
	 * with "\n" before the call and back up with "\033[A" after it.
	 */
	void repaintCompletionListing();

	/**
	 * @brief Takes ownership of the candidates for display and subsequent resize repaints.
	 */
	void displayCompletionMatches(std::vector<std::string> matches, int num_matches, int max_length);

	/**
	 * @brief Resets completion pagination, the cached common prefix and the repaint snapshot.
	 */
	void resetLineEditorPagination();
}
