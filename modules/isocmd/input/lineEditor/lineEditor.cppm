// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.input.lineEditor.lineEditor;

import std;

export extern "C++" {

	// Editor callback types
	using EditorCommand = int(int, int);
	using EditorHook = int();
	using EditorRedisplay = void();
	using EditorCompletion = std::vector<std::string>(std::string_view, int, int);
	using EditorInputReader = int(std::FILE*);
	using EditorCompletionDisplay = void(const std::vector<std::string>&, int, int);

	// History management
	void editorClearHistory();
	void editorAddHistory(std::string_view);
	const std::vector<std::string>& editorHistoryList();

	// Borrowed views, valid until the next buffer/prompt mutation or session exit.
	extern const char* editorLineBuffer;
	extern const char* editorPrompt;

	// Editing state
	extern int editorCursor, editorBufferEnd, editorDone;
	/// Enables the native editor's default SIGWINCH handling when no watcher is supplied.
	extern int editorCatchSigwinch;

	// Completion configuration
	extern int editorCompletionAppendCharacter, editorCompletionHandled;

	// Input configuration
	extern EditorInputReader* editorInputReader;

	// Editor hooks and command tracking
	extern EditorHook *editorEventHook, *editorStartupHook;
	/// Optional resize callback, invoked on the editor thread.
	extern EditorRedisplay* editorResizeHook;
	/// Nonblocking resize notification pipe; -1 selects timer fallback for an active hook.
	extern int editorResizeWakeFd;
	/// Opt in to periodic resize checks even when the wake pipe is available.
	extern bool editorResizeSafetyCheck;
	extern EditorRedisplay* editorRedisplayHook;
	extern EditorCompletion* editorCompletionHook;
	extern EditorCompletionDisplay* editorCompletionDisplayHook;
	extern EditorCommand* editorLastCommand;

	/**
	 * @brief Run an interactive line-editing session.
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

	// Keybinding management
	int editorBindKey(int, EditorCommand*);
	/// Rebind a byte or supported terminal sequence; returns -1 for unsupported sequences.
	int editorBindKeySequence(std::string_view, EditorCommand*);
	EditorCommand* editorKeySequenceHandler(std::string_view);

	// Input and buffer manipulation
	int editorReadByte(std::FILE*);
	int editorInsertKey(int, int);
	void editorInsertText(std::string_view);
	void editorReplaceLine(std::string_view);
	std::string editorCopyText(int, int);
	int editorSubmit(int, int);

	// History navigation
	int editorPreviousHistory(int, int);
	int editorNextHistory(int, int);

	// Prompt rendering and terminal dimensions
	void editorSetPrompt(std::string_view);
	void editorSetScreenSize(int, int);
	void editorRedisplay();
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

	// Completion commands
	int editorCompleteInternal(int);
	int editorComplete(int, int);

	/**
	 * @brief Query the terminal cursor row without losing user keystrokes.
	 * @return One-based cursor row, or zero if unavailable.
	 */
	int editorQueryCursorRow();

	// Pending input management
	void editorDiscardPendingInput() noexcept;
	int editorTakePendingInput() noexcept;

} // extern "C++"
