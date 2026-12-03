// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.write2usb.ui.resizeAndProgress;

import std;
import isocmd.write2usb.util.writeState;

export extern "C++" {
// --- Write theme forward declaration (used by WriteScreen + WriteValidation) ---

namespace UI {
	struct WriteTheme;
}

/**
 * @brief Live progress/result screen for a write2usb operation.
 *
 * Opaque handle returned by @ref performWriteOperation. It owns the keeper
 * thread that keeps the screen laid out correctly on terminal resize, and it
 * must stay alive until the caller has finished waiting for the user. The
 * destructor stops and joins the keeper and signal-relay threads. Defined in
 * resizeAndProgress.cpp.
 */
class WriteScreen;

// --- Opaque WriteScreen interface (defined in resizeAndProgress.cpp) ---
//
// WriteScreen is forward-declared above; these free functions are the only
// way to drive it. Start the screen before use; stop is idempotent.

/**
 * @brief Constructs a WriteScreen from the shared per-task progress vector,
 *        the shared WriteSync state and the active write theme.
 *
 * The screen captures shared_ptr copies of both shared objects, so it never
 * refers to the stack of the function that created it.
 */
std::shared_ptr<WriteScreen> createWriteScreen(
    std::shared_ptr<std::vector<ProgressInfo>> progressData,
    std::shared_ptr<WriteSync> sync,
    UI::WriteTheme theme);

/** @brief Prints the header and starts the keeper / relay threads. */
void startWriteScreen(WriteScreen& screen);

/** @brief Paints an immutable result screen; returns true if every row succeeded. Call once. */
bool finishWriteScreen(WriteScreen& screen, std::chrono::steady_clock::duration elapsed);

/**
 * @brief True if Ctrl+C is relayed into the shared condition variable, so a
 *        waiter on it is woken immediately on cancellation (no timed recheck).
 */
bool writeScreenCancelWakeable(const WriteScreen& screen);

/**
 * @brief Registers the program's "press Enter" prompt so that a terminal
 *        resize triggers repaintWriteScreen() instead of the keeper's own
 *        repaint path.
 */
void setWriteScreenPrompt(WriteScreen& screen, std::string prompt);

/**
 * @brief Re-emits the result screen at the current terminal width. Called by
 *        the pressEnterTo*WithRepaint() machinery on resize.
 */
void repaintWriteScreen(WriteScreen& screen);

/** @brief Stops and joins the keeper and relay threads. Safe to call twice. */
void stopWriteScreen(WriteScreen& screen);

/**
 * @brief Watches terminal resizes while the write confirmation prompt is active.
 *
 * The implementation and its signal/self-pipe state are kept in
 * resizeAndProgress.cpp. The painter callback redraws the prompt for the
 * supplied terminal width and returns the widths of the rendered lines.
 */
class ConfirmResizeWatcher {
public:
	using Painter = std::function<std::vector<std::size_t>(std::size_t cols)>;

	ConfirmResizeWatcher(Painter paint, std::size_t drawnCols,
	                     std::vector<std::size_t> drawnWidths);

	~ConfirmResizeWatcher();

	ConfirmResizeWatcher(const ConfirmResizeWatcher&) = delete;
	ConfirmResizeWatcher& operator=(const ConfirmResizeWatcher&) = delete;
	ConfirmResizeWatcher(ConfirmResizeWatcher&&) = delete;
	ConfirmResizeWatcher& operator=(ConfirmResizeWatcher&&) = delete;

	void stop();

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};


} // extern "C++"
