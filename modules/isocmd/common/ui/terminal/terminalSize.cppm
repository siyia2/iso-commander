// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file terminalSize.cppm
 * @brief Terminal dimensions and size queries.
 */

export module isocmd.common.ui.terminal.terminalSize;

import std;

export {
	/**
	 * @brief Terminal size in columns and rows; {0, 0} if it has never been known.
	 *
	 * Produced by @c terminalSize. @c cols and @c rows are both @c std::size_t
	 * copies of the @c winsize fields (`unsigned short` on POSIX), so each always
	 * fits in 32 bits and the packed representation described there is lossless.
	 */
	struct TermSize {
		std::size_t cols;
		std::size_t rows;

		/**
		 * @brief True when both dimensions are available for drawing.
		 */
		bool known() const noexcept { return cols && rows; }

		bool operator==(const TermSize&) const = default;
	};

	/**
	 * @brief Read stdout dimensions without consulting any cached value.
	 */
	TermSize queryTerminalSize();

	/**
	 * @brief Current terminal size in columns and rows.
	 *
	 * Queries @c TIOCGWINSZ on stdout and remembers every successful reading.
	 *
	 * @par Caching and fallback
	 * On success (a positive @c ws_col and @c ws_row), the new size is stored and
	 * returned. If the query fails, or reports a zero dimension — which happens
	 * when stdout is not a tty, is detached, or the pty is transiently resized —
	 * the last known good size is returned instead.
	 *
	 * Before the first successful query the result is @c {0, 0}. Callers treat
	 * that as "no limit": rows are printed unclipped rather than assumed to fit
	 * an arbitrary default.
	 *
	 * @par Thread safety
	 * The remembered size is one packed @c std::atomic<uint64_t>
	 * (`cols << 32 | rows`), so concurrent readers never observe a torn pair.
	 *
	 * @return The current size as @c {cols, rows}, or the last known good size if
	 *         the query fails; @c {0, 0} if no successful query has happened yet.
	 */
	TermSize terminalSize();

	/**
	 * @brief Terminal width in columns.
	 *
	 * Convenience wrapper around @c terminalSize.
	 *
	 * @return The terminal width in columns, or @c 0 if it has never been known.
	 */
	inline std::size_t terminalColumns() { return terminalSize().cols; }

	/**
	 * @brief Visible text of every prompt line except the last.
	 *
	 * Removes the line editor's \001/\002 invisible-text markers and returns the
	 * text before the last newline without that newline.
	 *
	 * @param prompt Full prompt string passed to @c editLine().
	 * @return Header text, or empty if the prompt contains no newline.
	 */
	std::string promptHeaderForRepaint(std::string_view prompt);
}
