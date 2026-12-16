// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file pagination.cpp
 * @brief Terminal pagination, navigation commands, and display toggles.
 */

module isocmd.ui.interface.pagination;

import std;
import isocmd.ui.info.help;

// Third-Party Library Headers
import isocmd.core.isoList;
import isocmd.settings.paginationState;
import isocmd.filter.backend.filterState;
import isocmd.input.terminalControl;
import isocmd.input.lineEditor.promptCompletion;
import isocmd.ui.display.display;
import isocmd.ui.display.lineEditorResize;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.cli.termSize;
import isocmd.ui.cli.textWidth;
import isocmd.ui.display.themes;
import isocmd.ui.info.verbose;
import isocmd.util.sort;
import isocmd.util.stringManipulation;

namespace {

	/**
	 * @brief Handles 'PgDn' (next page) and 'PgUp' (previous page) navigation commands.
	 *
	 * @param command The input command string from the user.
	 * @param totalPages The total number of available pages.
	 * @param currentPage Reference to the current page index, updated if navigation occurs.
	 * @param needsScreenClear Reference to the flag set to true if the screen needs to be cleared/redrawn.
	 * @return true if the command was a pagination command and successfully handled; false otherwise.
	 */
	bool handlePaginationCommand(const std::string& command, std::size_t totalPages, std::size_t& currentPage, bool& needsScreenClear) {

		if (command == "PgDn") {
			if (totalPages > 0 && currentPage < totalPages - 1)
				currentPage++;
			needsScreenClear = true;
			return true;
		}
		if (command == "PgUp") {
			if (currentPage > 0)
				currentPage--;
			needsScreenClear = true;
			return true;
		}
		return false;

	}

	/**
	 * @brief Handles 'g<num>' direct page-jump commands.
	 *
	 * @param command The input command string from the user.
	 * @param totalPages The total number of available pages.
	 * @param currentPage Reference to the current page index, updated if jump is valid.
	 * @param needsScreenClear Reference to the flag set to true if the screen needs to be cleared/redrawn.
	 * @return true if the command matched the go-to pattern and was handled; false otherwise.
	 */
	bool handleGoToCommand(const std::string& command, std::size_t totalPages, std::size_t& currentPage, bool& needsScreenClear) {

		if (command.size() >= 2 && command[0] == 'g' && std::isdigit(command[1])) {
			try {
				int pageNum = std::stoi(command.substr(1)) - 1;
				if (totalPages > 0 && pageNum >= 0 && pageNum < static_cast<int>(totalPages)) {
					currentPage = pageNum;
					needsScreenClear = true;
				}
			} catch (...) {}
			return true;
		}
		return false;

	}

	/**
	 * @brief Handles the '?' help command, updating ISO list state and triggering help selections.
	 *
	 * @param filteringIndicator Shared flag indicating an active filter interaction.
	 * @param isUnmount Flag indicating whether the current operation is 'umount'.
	 * @param isMount Flag indicating whether the current operation is 'mount'.
	 * @param isAtISOList Pointer to an atomic boolean tracking ISO list position state.
	 * @param needsScreenClear Reference to the flag set to true if the screen needs to be cleared/redrawn.
	 */
	void handleHelpCommand(bool isUnmount, bool isMount, std::atomic<bool>* isAtISOList, bool& needsScreenClear, std::atomic<bool>* filteringIndicator) {

		bool isAtISOListForHelp = isAtISOList ? isAtISOList->load() : false;
		if (isAtISOList) isAtISOList->store(false);
		helpSelections(isAtISOListForHelp, isUnmount, isMount);
		if (filteringIndicator) filteringIndicator->store(false);
		needsScreenClear = true;

	}

	/**
	 * @brief Handles the '*' filename-only toggle command and refreshes sorting/filtering indices.
	 *
	 * @param filteredFiles Paths retained by the active filter.
	 * @param isUnmount Flag indicating whether the current operation is 'umount' (disables toggle).
	 * @param isFiltered Flag indicating if the current file list is filtered.
	 * @param isConversion Flag indicating if the current operation is an ISO conversion.
	 * @param needsSorting Reference to a flag indicating whether sorting needs to be re-run.
	 * @param needsScreenClear Reference to the flag set to true if the screen needs to be cleared/redrawn.
	 */
	void handleToggleNamesCommand(bool isUnmount, bool isFiltered, bool isConversion, bool& needsSorting, bool& needsScreenClear, std::vector<std::string>& filteredFiles) {

		if (!isUnmount) {
			displayConfig::toggleNamesOnly = !displayConfig::toggleNamesOnly;
			sortAfterFilenamesOnlyFlag();

			if (isFiltered && activeFilter.has_value()) {
				refreshFilteredSourceIndices(
					GlobalState::globalIsoFileList,
					activeFilter,
					filteredFiles
				);
			}
		}

		if (isConversion) {
			needsSorting = true;
		}
		needsScreenClear = true;

	}

	/**
	 * @brief Handles the '~' full-path display toggle command based on the active operation context.
	 *
	 * @param isMount Flag indicating whether the current operation is 'mount'.
	 * @param isUnmount Flag indicating whether the current operation is 'umount'.
	 * @param isWrite Flag indicating whether the current operation is 'write2usb'.
	 * @param isConversion Flag indicating whether the current operation is an ISO conversion.
	 * @param needsScreenClear Reference to the flag set to true if the screen needs to be cleared/redrawn.
	 */
	void handleToggleFullListCommand(bool isMount, bool isUnmount, bool isWrite, bool isConversion, bool& needsScreenClear) {

		if      (isMount      && !displayConfig::toggleNamesOnly) displayConfig::toggleFullListMount       = !displayConfig::toggleFullListMount;
		else if (isUnmount)                                       displayConfig::toggleFullListUmount      = !displayConfig::toggleFullListUmount;
		else if (isWrite      && !displayConfig::toggleNamesOnly) displayConfig::toggleFullListWrite2usb   = !displayConfig::toggleFullListWrite2usb;
		else if (isConversion && !displayConfig::toggleNamesOnly) displayConfig::toggleFullListConvert2iso = !displayConfig::toggleFullListConvert2iso;
		else if               (!displayConfig::toggleNamesOnly)   displayConfig::toggleFullListCpMvRm      = !displayConfig::toggleFullListCpMvRm;
		needsScreenClear = true;

	}

} // namespace

/**
 * @brief Processes standard navigation and help commands for the main application loop.
 *
 * Handles 'PgDn' (next page), 'PgUp' (prev page), 'g<num>' (go to page),
 * '//' (no-op guard), '?' (help), '*' (filename-only toggle), and '~'
 * (full-path toggle).
 *
 * @param filteringIndicator Shared flag indicating an active filter interaction.
 * @param command The command string entered by the user.
 * @param position References to total pages and current page.
 * @param isFiltered Flag indicating if the file list is currently filtered.
 * @param needsScreenClear Flag set to true if the screen requires a refresh/clear.
 * @param operation The current operation context (e.g., "mount", "umount", "write2usb").
 * @param needsSorting Flag set to true if re-sorting is required after a toggle.
 * @param isAtISOList Pointer to an atomic boolean tracking ISO list state.
 * @param filteredFiles Vector containing filtered filenames.
 * @return true if the command was handled (caller should usually continue the loop);
 *         false if it was not recognized.
 */
bool processPaginationHelpAndDisplay(const std::string& command, PaginationPosition position,
	bool& isFiltered, bool& needsScreenClear, const std::string& operation,
	bool& needsSorting, std::atomic<bool>* isAtISOList,
	std::vector<std::string>& filteredFiles, std::atomic<bool>* filteringIndicator) {

	auto& [totalPages, currentPage] = position;

	const bool isMount      = (operation == "mount");
	const bool isUnmount    = (operation == "umount");
	const bool isWrite      = (operation == "write2usb");
	static constexpr std::string_view conversionOperations[] = {
		"ccd2iso", "mdf2iso", "nrg2iso", "daa2iso",
		"uif2iso", "b5i2iso", "cdi2iso", "pdi2iso"
	};
	const bool isConversion = std::ranges::find(conversionOperations, operation) != std::end(conversionOperations);

	if (command.find("//") != std::string::npos)
		return true;

	if (totalPages > 0 && currentPage >= totalPages)
		currentPage = totalPages - 1;

	if (handlePaginationCommand(command, totalPages, currentPage, needsScreenClear)) return true;

	if (handleGoToCommand(command, totalPages, currentPage, needsScreenClear)) return true;

	if (command == "?") {
		handleHelpCommand(isUnmount, isMount, isAtISOList, needsScreenClear, filteringIndicator);
		return true;
	}

	if (command == "*") {
		handleToggleNamesCommand(isUnmount, isFiltered, isConversion, needsSorting, needsScreenClear, filteredFiles);
		return true;
	}

	if (command == "~") {
		handleToggleFullListCommand(isMount, isUnmount, isWrite, isConversion, needsScreenClear);
		return true;
	}

	return false;

}

/**
 * @brief Fit a copy, move or delete preview to the current terminal width.
 * Keep the arrow and filename visible before allocating space to the directory.
 */
static std::string selectedPathRow(std::string_view path, std::size_t usableCols, const CpMvRmColors& colors) {

	const auto slash = path.rfind('/');
	const auto name = slash == path.npos ? path : path.substr(slash + 1);
	std::string row;
	row.reserve(path.size() + 64);
	appendText(row, {colors.arrow, "-> "});

	if (slash != path.npos) {
		const auto dir = path.substr(0, slash);
		const auto reserved = visibleWidth(row) + utf8Cols(name);
		if (auto shown = fitListDirectory(dir, reserved, usableCols)) {
			row += colors.dir;
			if (shown->size() < dir.size()) row += "…";
			appendText(row, {*shown, "/"});
		}
	}

	appendText(row, {colors.iso, name});
	if (usableCols) fitRowToWidth(row, 0, usableCols);
	appendText(row, {UI::Palette::BoldReset, "\n"});
	return row;

}

/**
 * @brief Renders a single page of entries with optional pagination headers and footers.
 *
 * Clears the scroll buffer, optionally displays errors, and outputs the subset of
 * entries corresponding to the given page index along with pagination navigation hints.
 *
 * @param entries             Sorted, unclipped ISO display paths.
 * @param currentPage         Current page index (0-based) to render.
 * @param disablePagination   True if pagination is bypassed (all items fit on one page).
 * @param totalPages          Total number of available pages.
 * @param c                   Color theme configuration for list output.
 * @param withErrors          True to display error messages before the list, false otherwise.
 */
static void drawPaginatedPage(const std::vector<std::string>& entries,
	std::size_t currentPage,
	bool disablePagination,
	std::size_t totalPages,
	const PrintListTheme& c,
	bool withErrors) {

	const std::size_t totalEntries = entries.size();
	const std::size_t start = disablePagination ? 0 : (currentPage * GlobalState::ITEMS_PER_PAGE);
	const std::size_t end = disablePagination ? totalEntries : std::min(start + GlobalState::ITEMS_PER_PAGE, totalEntries);

	SyncOutput sync;

	clearScrollBuffer();
	if (withErrors) displayErrors();

	// 1. One newline above the list
	std::cout << "\n";

	// 2. Pagination header (only if enabled)
	if (!disablePagination) {
		std::cout << c.head << "Page "
		          << c.accent << (currentPage + 1)
		          << c.head << "/" << c.num << totalPages
		          << c.head << " (Items ("
		          << c.accent << (start + 1) << "-" << end
		          << c.head << ")/" << c.num << totalEntries
		          << c.head << ")"
		          << UI::Palette::BoldReset << "\n\n";
	}

	// 3. Refit only the visible page, without changing its order.
	const auto cols = terminalSize().cols;
	const auto usableCols = cols > 1 ? cols - 1 : 0;
	const auto colors = getCpMvRmColors();
	for (std::size_t i = start; i < end; ++i) {
		std::cout << selectedPathRow(entries[i], usableCols, colors);
	}

	// 4. Pagination footer (only if enabled and more than one page)
	if (!disablePagination && totalPages > 1) {
		std::cout << "\n" << c.head;
		if (currentPage > 0)               std::cout << "[PgUp] Prev | ";
		if (currentPage < totalPages - 1)  std::cout << "[PgDn] Next | ";
		std::cout << "[g#] ↵ GoTo" << UI::Palette::BoldReset << "\n";
	}

}

/**
 * @brief Parses and executes navigation commands such as page turns or direct jumps.
 *
 * Recognizes inputs like "PgUp", "PgDn", or page jump commands matching "g<num>".
 * Updates the current page reference and page-turn flag if a valid page change
 * is possible. Recognized navigation commands are consumed even when they
 * cannot change the current page.
 *
 * @param userInput    The trimmed string input provided by the user.
 * @param totalPages   Total number of valid pages available.
 * @param currentPage  Reference to the current page index (modified if navigation succeeds).
 * @param isPageTurn   Reference to the page-turn flag (set to true if the page changes).
 * @return true        If the input is a recognized navigation command.
 * @return false       If the input is not a recognized navigation command.
 */
static bool handleNavigation(const std::string& userInput,
	std::size_t totalPages,
	std::size_t& currentPage,
	bool& isPageTurn) {

	if (userInput.empty()) return false;

	if (userInput.size() >= 2 &&
		userInput[0] == 'g' &&
		std::isdigit(static_cast<unsigned char>(userInput[1]))) {
		try {
			const std::size_t requestedPage = std::stoul(userInput.substr(1));

			if (requestedPage >= 1 && requestedPage <= totalPages) {
				currentPage = requestedPage - 1;
				isPageTurn = true;
			}
		} catch (...) {}

		return true;
	}
	else if (userInput == "PgDn") {
		if (totalPages > 0 && currentPage < totalPages - 1) {
			++currentPage;
			isPageTurn = true;
		}

		return true;
	}
	else if (userInput == "PgUp") {
		if (currentPage > 0) {
			--currentPage;
			isPageTurn = true;
		}

		return true;
	}

	return false;

}

/**
 * @brief Paginated display loop used by secondary prompts (e.g. confirming
 * files for Copy/Move/Delete).
 *
 * Draws the current page, reads a line, and handles in-loop navigation
 * ('PgDn' / 'PgUp' / 'g<num>'); anything else is returned to the caller.
 *
 * Optionally disables line editor Tab completion for the duration of input,
 * preventing completion matches from being displayed. The previous Tab
 * binding and completion callback are restored automatically afterward.
 *
 * @param entries              Sorted, unclipped ISO display paths.
 * @param promptPrefix         Text prepended to the prompt string.
 * @param promptSuffix         Text appended to the prompt string.
 * @param setupEnvironmentFn   Callback to refresh the environment (e.g. re-print
 *                             static headers).
 * @param isPageTurn           Set to true when the last input was a pagination
 *                             command, false otherwise.
 * @param currentPage          Current page index (0-based). Persists across calls
 *                             to avoid resetting on re-entry.
 * @param disableTabCompletion Set to true to disable Tab completion temporarily;
 *                             defaults to false.
 * @return std::string         The user's non-navigation input string, or "EOF_SIGNAL" on Ctrl+D.
 */
std::string handlePaginatedDisplay(const std::vector<std::string>& entries,
	const std::string& promptPrefix,
	const std::string& promptSuffix,
	const std::function<void()>& setupEnvironmentFn,
	bool& isPageTurn,
	std::size_t& currentPage,
	bool disableTabCompletion) {

	const PrintListTheme c = getListColors();

	bool disablePagination = (GlobalState::ITEMS_PER_PAGE <= 0 || entries.size() <= GlobalState::ITEMS_PER_PAGE);
	std::size_t totalEntries = entries.size();
	std::size_t totalPages = disablePagination ? 1 : ((totalEntries + GlobalState::ITEMS_PER_PAGE - 1) / GlobalState::ITEMS_PER_PAGE);

	auto drawPage = [&](bool withErrors) {

		drawPaginatedPage(entries, currentPage, disablePagination, totalPages, c, withErrors);

	};

	while (true) {
		SyncOutput promptFrame;
		if (setupEnvironmentFn) setupEnvironmentFn();

		drawPage(true);

		const std::string finalPrompt = promptPrefix + promptSuffix;

		const auto repaint = [&] {

			drawPage(false);
			std::cout << promptHeaderForRepaint(finalPrompt) << "\n";
			repaintCompletionListing();
			std::cout << "\033[A";

		};

		EditorLine input = editLineWithResize(
			finalPrompt, repaint, disableTabCompletion
		);

		if (!input) return "EOF_SIGNAL";

		std::string userInput = trimWhitespace(*input);

		if (handleNavigation(userInput, totalPages, currentPage, isPageTurn)) continue;

		isPageTurn = false;
		return userInput;
	}

}
