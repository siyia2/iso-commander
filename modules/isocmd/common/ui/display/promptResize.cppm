// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file promptResize.cppm
 * @brief Resize handling for interactive editor prompts.
 */

export module isocmd.common.ui.display.promptResize;

import std;
import isocmd.common.ui.terminal.terminalSize;
import isocmd.common.input.lineEditor.lineEditor;

export {
	/**
	 * @brief Repaints a screen when the terminal size changes while a line editor
	 *        prompt waits.
	 *
	 * Construct it immediately before @c editLine() and let it go out of scope
	 * immediately after (or use @c editLineWithResize).
	 *
	 * While it exists:
	 * - a @c SIGWINCH handler is installed;
	 * - a nonblocking wake pipe notifies @c editorResizeHook of terminal-size changes;
	 * - the line editor's screen dimensions are updated;
	 * - the repaint callback redraws the screen;
	 * - the line editor restores the prompt and any half-typed input.
	 *
	 * All terminal and line editor access stays on the calling thread.
	 *
	 * @note Only one watcher may be active at a time: the resize hook and
	 *       the @c SIGWINCH handler are process-global.
	 *
	 * @see editLineWithResize
	 */
	class ListResizeWatcher {
	public:
		/**
		 * @brief Redraws the screen (see the callback contract above).
		 */
		using Repaint = std::function<void()>;

		/**
		 * @brief Installs the @c SIGWINCH handler and the resize hook.
		 *
		 * @param repaint Repaint callback.
		 */
		explicit ListResizeWatcher(Repaint repaint);

		/**
		 * @brief Calls @ref stop.
		 */
		~ListResizeWatcher();

		/**
		 * @brief Disallow copy construction of this ListResizeWatcher instance.
		 */
		ListResizeWatcher(const ListResizeWatcher&) = delete;

		/**
		 * @brief Disallow copy assignment of this ListResizeWatcher instance.
		 */
		ListResizeWatcher& operator=(const ListResizeWatcher&) = delete;

		/**
		 * @brief Restores the previous SIGWINCH handler, resize hook and wake descriptor.
		 *
		 * Safe to call more than once.
		 */
		void stop();

	private:
		Repaint repaint_;
		TermSize last_;
		EditorRedisplay* prevHook_;
		int prevWakeFd_;

		/** @brief Dispatch a resize to the active watcher on the editor thread. */
		static void listResizeHook();
	};

	/**
	 * @brief Draw only the prompt/input row, without invoking a live-preview hook.
	 * Falls back to native line editor when no fixed prompt is active.
	 */
	void redisplayPrompt();

	/**
	 * @brief A submitted line, or no value on EOF.
	 */
	using EditorLine = std::optional<std::string>;

	/**
	 * @brief Wraps @c editLine() with terminal resize handling and optional
	 *        Tab-completion control.
	 *
	 * The prompt remains visible while the editable input scrolls horizontally,
	 * preserving the surrounding UI and the complete input buffer. Existing
	 * custom redisplay hooks (such as the live Filter preview) can retain control
	 * of list repainting and delegate the input row to @c redisplayPrompt().
	 *
	 * @param prompt               Prompt passed to @c editLine().
	 * @param repaint              Callback invoked on terminal resize; nullptr
	 *                             keeps ordinary prompt-only resize handling.
	 * @param disableTabCompletion When true, suppresses Tab completion for the
	 *                             duration of the call.
	 *
	 * @return The line read, or null on EOF (Ctrl+D).
	 */
	EditorLine editLineWithResize(
		const std::string& prompt,
		ListResizeWatcher::Repaint repaint = nullptr,
		bool disableTabCompletion = false);

	/** @brief Read a prompt using an existing resize pipe and its repaint callback. */
	EditorLine editWithResizePipe(const std::string& prompt, int fd,
		const std::function<void()>& repaint, bool safetyCheck);
}
