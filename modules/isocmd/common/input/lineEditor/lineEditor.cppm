// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file lineEditor.cppm
 * @brief Native line editor entry points, callbacks and shared prompt state.
 */

export module isocmd.common.input.lineEditor.lineEditor;

import std;

export {
	/**
	 * Editor callback types
	 */
	using EditorCommand = int(int, int);
	using EditorHook = int();
	using EditorRedisplay = void();
	using EditorCompletion = std::vector<std::string>(std::string_view, int, int);
	using EditorInputReader = int(std::FILE*);
	using EditorCompletionDisplay = void(const std::vector<std::string>&, int, int);

	/**
	 * History management
	 */
	/**
	 * @brief Clears stored history and resets the active session's history navigation state.
	 */
	void editorClearHistory();

	/**
	 * @brief Appends a nonempty entry to the in-memory history.
	 */
	void editorAddHistory(std::string_view);

	/**
	 * @brief Exposes the in-memory history for reading.
	 */
	const std::vector<std::string>& editorHistoryList();

	/**
	 * Borrowed views, valid until the next buffer/prompt mutation or session exit.
	 */
	extern const char* editorLineBuffer;
	extern const char* editorPrompt;

	/**
	 * Editing state
	 */
	extern int editorCursor, editorBufferEnd, editorDone;

	/**
	 * @brief Enables the native editor's default SIGWINCH handling when no watcher is supplied.
	 */
	extern int editorCatchSigwinch;

	/**
	 * Completion configuration
	 */
	extern int editorCompletionAppendCharacter, editorCompletionHandled;

	/**
	 * Input configuration
	 */
	extern EditorInputReader* editorInputReader;

	/**
	 * Editor hooks and command tracking
	 */
	extern EditorHook *editorEventHook, *editorStartupHook;

	/**
	 * @brief Optional resize callback, invoked on the editor thread.
	 */
	extern EditorRedisplay* editorResizeHook;

	/**
	 * @brief Nonblocking resize notification pipe; -1 selects timer fallback for an active hook.
	 */
	extern int editorResizeWakeFd;

	/**
	 * @brief Opt in to periodic resize checks even when the wake pipe is available.
	 */
	extern bool editorResizeSafetyCheck;
	extern EditorRedisplay* editorRedisplayHook;
	extern EditorCompletion* editorCompletionHook;
	extern EditorCompletionDisplay* editorCompletionDisplayHook;
	extern EditorCommand* editorLastCommand;

	/**
	 * @brief Run an interactive line-editing session.
	 *
	 * @param prompt Prompt displayed before the input buffer.
	 * @param afterInitialDraw Optional callback after the first redisplay, before input.
	 * @return Submitted input, or std::nullopt on EOF or an active session.
	 */
	std::optional<std::string> editLine(std::string_view prompt, void (*afterInitialDraw)() = nullptr);

	/**
	 * @brief Initialize UTF-8 character decoding.
	 * @note Call at process startup, before creating worker threads.
	 */
	void editorInitializeLocale();

	/**
	 * Keybinding management
	 */
	/**
	 * @brief Sets or clears a single-byte keybinding.
	 */
	int editorBindKey(int, EditorCommand*);

	/**
	 * @brief Rebind a byte or supported terminal sequence; returns -1 for unsupported sequences.
	 */
	int editorBindKeySequence(std::string_view, EditorCommand*);

	/**
	 * @brief Looks up the handler for a byte or terminal key sequence.
	 */
	EditorCommand* editorKeySequenceHandler(std::string_view);

	/**
	 * Input and buffer manipulation
	 */
	/**
	 * @brief Reads one byte from the supplied stream descriptor, retrying on EINTR.
	 */
	int editorReadByte(std::FILE*);

	/**
	 * @brief Inserts repeated copies of a nonzero byte.
	 */
	int editorInsertKey(int, int);

	/**
	 * @brief Inserts text at the cursor.
	 */
	void editorInsertText(std::string_view);

	/**
	 * @brief Replaces the entire active input buffer.
	 */
	void editorReplaceLine(std::string_view);

	/**
	 * @brief Copies a clamped byte range from the active input buffer.
	 */
	std::string editorCopyText(int, int);

	/**
	 * @brief Marks the active input session as complete.
	 */
	int editorSubmit(int, int);

	/**
	 * History navigation
	 */
	/**
	 * @brief Navigates backward through history, preserving edits and the current draft.
	 */
	int editorPreviousHistory(int, int);

	/**
	 * @brief Navigates forward through history, retaining edits and restoring the draft at the end.
	 */
	int editorNextHistory(int, int);

	/**
	 * Prompt rendering and terminal dimensions
	 */
	/**
	 * @brief Stores the prompt and updates the exposed prompt pointer.
	 */
	void editorSetPrompt(std::string_view);

	/**
	 * @brief Synchronizes the cached terminal dimensions with the resize watcher.
	 */
	void editorSetScreenSize(int, int);

	/**
	 * @brief Renders the prompt and buffer using the fallback redisplay implementation.
	 */
	void editorRedisplay();

	/**
	 * @brief Requests an immediate redraw through the configured redisplay hook.
	 */
	int editorForcedUpdateDisplay();

	/**
	 * @brief Sort and deduplicate completion candidates.
	 *
	 * When multiple candidates remain, the first element contains
	 * their common prefix, followed by the individual matches.
	 *
	 * @return Normalized completion candidates.
	 */
	std::vector<std::string> editorCompletionMatches(std::vector<std::string>);

	/**
	 * Completion commands
	 */
	/**
	 * @brief Completes the token preceding the cursor using the configured completion hook.
	 */
	int editorCompleteInternal(int);

	/**
	 * @brief Completes the current token or displays matches on a repeated Tab press.
	 */
	int editorComplete(int, int);

	/**
	 * @brief Query the terminal cursor row without losing user keystrokes.
	 * @return One-based cursor row, or zero if unavailable.
	 */
	int editorQueryCursorRow();

	/**
	 * Pending input management
	 */
	/**
	 * @brief Discards all queued typeahead bytes.
	 */
	void editorDiscardPendingInput() noexcept;

	/**
	 * @brief Removes the oldest queued typeahead byte.
	 */
	int editorTakePendingInput() noexcept;
}
