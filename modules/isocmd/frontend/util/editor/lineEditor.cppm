// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file lineEditor.cppm
 * @brief Native line editor entry points, callbacks and shared prompt state.
 */

export module isocmd.frontend.util.editor.lineEditor;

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
	using EditorCompletionDisplay = void(std::vector<std::string>, int, int);

	/**
	 * History management
	 */
	/**
	 * @brief Clears stored history and resets the active session's history navigation state.
	 */
	void editorClearHistory();

	/**
	 * @brief Appends a nonempty entry to the in-memory history.
	 *
	 * @param s Entry to store.
	 */
	void editorAddHistory(std::string_view s);

	/**
	 * @brief Exposes the in-memory history for reading.
	 *
	 * @return Const reference to the stored entries in insertion order.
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
	 *
	 * @param key Byte value in the range 0–255.
	 * @param fn Command handler, or nullptr to unbind.
	 * @return Zero on success, or -1 for an invalid byte value.
	 */
	int editorBindKey(int key, EditorCommand* fn);

	/**
	 * @brief Rebind a byte or supported terminal sequence; returns -1 for unsupported sequences.
	 */
	int editorBindKeySequence(std::string_view, EditorCommand*);

	/**
	 * @brief Looks up the handler for a byte or terminal key sequence.
	 *
	 * @param key Key sequence to look up.
	 * @return Bound command, or nullptr if no active binding exists.
	 */
	EditorCommand* editorKeySequenceHandler(std::string_view key);

	/**
	 * Input and buffer manipulation
	 */
	/**
	 * @brief Reads one byte from the supplied stream descriptor, retrying on EINTR.
	 *
	 * @param stream Input stream whose file descriptor is read.
	 * @return Unsigned byte value, or @c EOF on end of input or read failure.
	 */
	int editorReadByte(std::FILE* stream);

	/**
	 * @brief Inserts repeated copies of a nonzero byte.
	 *
	 * @param count Number of copies; nonpositive values are ignored.
	 * @param key Byte value in the range 1–255.
	 * @return Zero, following the editor command convention.
	 */
	int editorInsertKey(int count, int key);

	/**
	 * @brief Inserts text at the cursor.
	 *
	 * @param text Text to insert.
	 */
	void editorInsertText(std::string_view text);

	/**
	 * @brief Replaces the entire active input buffer.
	 *
	 * Preserves the previous cursor offset, clamped to the new buffer length.
	 *
	 * @param text New buffer contents.
	 */
	void editorReplaceLine(std::string_view text);

	/**
	 * @brief Copies a clamped byte range from the active input buffer.
	 *
	 * @param a Inclusive starting byte offset.
	 * @param b Exclusive ending byte offset.
	 * @return Owning copy of the range, or an empty string without an active session.
	 */
	std::string editorCopyText(int a, int b);

	/**
	 * @brief Marks the active input session as complete.
	 */
	int editorSubmit(int, int);

	/**
	 * History navigation
	 */
	/**
	 * @brief Navigates backward through history, preserving edits and the current draft.
	 *
	 * @param count Number of entries to move backward; nonpositive values do not move.
	 * @return Zero, following the editor command convention.
	 */
	int editorPreviousHistory(int count, int);

	/**
	 * @brief Navigates forward through history, retaining edits and restoring the draft at the end.
	 *
	 * @param count Number of entries to move forward; nonpositive values do not move.
	 * @return Zero, following the editor command convention.
	 */
	int editorNextHistory(int count, int);

	/**
	 * Prompt rendering and terminal dimensions
	 */
	/**
	 * @brief Stores the prompt and updates the exposed prompt pointer.
	 *
	 * @param prompt Prompt text to copy into editor-owned storage.
	 */
	void editorSetPrompt(std::string_view prompt);

	/**
	 * @brief Synchronizes the cached terminal dimensions with the resize watcher.
	 *
	 * @param rows Terminal height in rows.
	 * @param cols Terminal width in columns.
	 */
	void editorSetScreenSize(int rows, int cols);

	/**
	 * @brief Renders the prompt and buffer using the fallback redisplay implementation.
	 *
	 * Strips prompt marker bytes, renders control bytes visibly, and repositions the cursor using
	 * byte offsets. Production interactive prompts use the custom FixedPrompt renderer.
	 */
	void editorRedisplay();

	/**
	 * @brief Requests an immediate redraw through the configured redisplay hook.
	 *
	 * @return Zero.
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
	 *
	 * Uses filesystem completion when the hook returns no candidates without marking completion
	 * handled.
	 *
	 * @param mode Completion mode: ? for listing only, ! for insertion and listing, or another value for insertion only.
	 * @return Zero, following the editor command convention.
	 */
	int editorCompleteInternal(int mode);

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
	 *
	 * @return Unsigned byte value, or -1 when the queue is empty.
	 */
	int editorTakePendingInput() noexcept;
}
