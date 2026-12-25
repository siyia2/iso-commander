// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file pagination.cpp
 * @brief Terminal pagination, navigation commands, and display toggles.
 */

module isocmd.frontend.tui.nav.pagination;

import isocmd.frontend.tui.list.resort;
import std;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.frontend.tui.info.help;

/**
 * Third-Party Library Headers
 */
import isocmd.backend.database.isoList;
import isocmd.backend.search.images.cache;
import isocmd.backend.filter.engine;
import isocmd.frontend.common.terminal.control;
import isocmd.frontend.common.editor.bindings.completion;
import isocmd.backend.config.display;
import isocmd.frontend.common.prompts.resize;
import isocmd.frontend.common.terminal.syncOutput;
import isocmd.frontend.common.terminal.size;
import isocmd.frontend.common.terminal.textWidth;
import isocmd.backend.display.themes;
import isocmd.frontend.common.output.verbose;
import isocmd.backend.text.manipulation;

/**
 * @brief Parse a decimal prefix just as the editor's previous stoi/stoul calls did.
 * A recognized but invalid jump must never become an operation selection.
 */
static PageAction jumpToPage(std::string_view command, std::size_t total, std::size_t& page) {
	if (command.size() < 2 || command.front() != 'g' || command[1] < '0' || command[1] > '9') {
		return PageAction::Input;
	}
	std::size_t target = 0;
	const auto parsed = std::from_chars(command.data() + 1, command.data() + command.size(), target);
	if (parsed.ec != std::errc{} || !target || target > total) {
		return PageAction::Invalid;
	}
	page = target - 1;
	return PageAction::Selected;
}

/**
 * @brief Move within the page bounds or delegate a direct jump to the parser.
 */
PageAction navigatePage(std::string_view command, std::size_t total, std::size_t& page, bool signedJump) {
	if (command == "PgUp") {
		if (!page) {
			return PageAction::Boundary;
		}
		--page;
	} else if (command == "PgDn") {
		if (!total || page >= total - 1) {
			return PageAction::Boundary;
		}
		++page;
	} else {
		if (signedJump) {
			total = std::min(total, std::size_t(std::numeric_limits<int>::max()));
		}
		return jumpToPage(command, total, page);
	}
	return PageAction::Selected;
}

namespace {
	/** @brief Leave list mode while displaying selection help. */
	void handleHelpCommand(bool isUnmount, bool isMount, std::atomic<bool>* atList,
		std::atomic<bool>* filtering) {
		bool wasAtList = atList && atList->exchange(false);
		helpSelections(wasAtList, isUnmount, isMount);
		if (filtering) {
			filtering->store(false);
		}
	}

	/** @brief Rebuild filtered indices after switching the filename sort key. */
	void toggleNames(bool filtered, std::vector<std::string>& files, const ImageFormatInfo* conversion) {
		displayConfig::toggleNamesOnly = !displayConfig::toggleNamesOnly;
		sortAfterFilenamesOnlyFlag();
		if (!filtered || !activeFilter) {
			return;
		}
		if (conversion) {
			auto& entry = imageCaches.entry(*ImageCacheStore::kindFor(conversion->key));
			std::lock_guard lock(entry.mutex);
			refreshFilteredSourceIndices(entry.files, activeFilter, files);
		} else {
			auto lock = isoListStore.lock();
			refreshFilteredSourceIndices(isoListStore.view(), activeFilter, files);
		}
	}

	/** @brief Select the layout setting that belongs to the current operation. */
	bool& listLayout(std::string_view operation, bool conversion) {
		if (operation == "umount") {
			return displayConfig::toggleFullListUmount;
		}
		if (operation == "mount") {
			return displayConfig::toggleFullListMount;
		}
		if (operation == "write2usb") {
			return displayConfig::toggleFullListWrite2usb;
		}
		if (conversion) {
			return displayConfig::toggleFullListConvert2iso;
		}
		return displayConfig::toggleFullListCpMvRm;
	}

	/** @brief Apply one of the two display switches, preserving disabled commands. */
	bool changeLayout(std::string_view command, std::string_view operation,
		bool filtered, bool& needsSorting, std::vector<std::string>& files) {
		const bool unmount = operation == "umount";
		const auto format = std::ranges::find(imageFormats, operation, &ImageFormatInfo::operation);
		const bool conversion = format != std::end(imageFormats);
		if (command == "*") {
			if (!unmount) {
				toggleNames(filtered, files, conversion ? format : nullptr);
			}
			if (conversion) {
				needsSorting = !filtered;
			}
		} else if (command == "~") {
			if (unmount || !displayConfig::toggleNamesOnly) {
				auto& full = listLayout(operation, conversion);
				full = !full;
			}
		} else {
			return false;
		}
		return true;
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

	if (command.find("//") != std::string::npos) {
		return true;
	}

	if (totalPages > 0 && currentPage >= totalPages) {
		currentPage = totalPages - 1;
	}

	const auto action = navigatePage(command, totalPages, currentPage, true);
	if (action != PageAction::Input) {
		if (action != PageAction::Invalid) {
			needsScreenClear = true;
		}
		return true;
	}

	if (command == "?") {
		handleHelpCommand(operation == "umount", operation == "mount", isAtISOList, filteringIndicator);
	} else if (!changeLayout(command, operation, isFiltered, needsSorting, filteredFiles)) {
		return false;
	}
	needsScreenClear = true;
	return true;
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
			if (shown->size() < dir.size()) {
				row += "…";
			}
			appendText(row, {*shown, "/"});
		}
	}

	appendText(row, {colors.iso, name});
	if (usableCols) {
		fitRowToWidth(row, 0, usableCols);
	}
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
	if (withErrors) {
		displayErrors();
	}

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
		if (currentPage > 0) {
			std::cout << "[PgUp] Prev | ";
		}
		if (currentPage < totalPages - 1) {
			std::cout << "[PgDn] Next | ";
		}
		std::cout << "[g#] ↵ GoTo" << UI::Palette::BoldReset << "\n";
	}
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
 * @param finalPrompt Complete prompt, including the blank line above it.
 * @param setupEnvironmentFn Receives whether a valid navigation request preceded this draw.
 * @param currentPage          Current page index (0-based). Persists across calls
 *                             to avoid resetting on re-entry.
 * @param disableTabCompletion Set to true to disable Tab completion temporarily;
 *                             defaults to false.
 * @return std::string         The user's non-navigation input string, or "EOF_SIGNAL" on Ctrl+D.
 */
std::string handlePaginatedDisplay(const std::vector<std::string>& entries,
	const std::string& finalPrompt,
	const std::function<void(bool)>& setupEnvironmentFn,
	std::size_t& currentPage,
	bool disableTabCompletion) {
	const PrintListTheme c = getListColors();

	bool disablePagination = (GlobalState::ITEMS_PER_PAGE <= 0 || entries.size() <= GlobalState::ITEMS_PER_PAGE);
	std::size_t totalEntries = entries.size();
	std::size_t totalPages = disablePagination ? 1 : ((totalEntries + GlobalState::ITEMS_PER_PAGE - 1) / GlobalState::ITEMS_PER_PAGE);

	bool isPageTurn = false;
	auto drawPage = [&](bool withErrors) {
		drawPaginatedPage(entries, currentPage, disablePagination, totalPages, c, withErrors);
	};

	while (true) {
		SyncOutput promptFrame;
		setupEnvironmentFn(isPageTurn);

		drawPage(true);



		const auto repaint = [&] {
			drawPage(false);
			std::cout << promptHeaderForRepaint(finalPrompt) << "\n";
			repaintCompletionListing();
			std::cout << "\033[A";
		};

		EditorLine input = editLineWithResize(
			finalPrompt, repaint, disableTabCompletion
		);

		if (!input) {
			return "EOF_SIGNAL";
		}

		std::string userInput = trimWhitespace(*input);

		const auto action = navigatePage(userInput, totalPages, currentPage);
		if (action == PageAction::Selected) {
			isPageTurn = true;
		}
		if (action == PageAction::Input) {
			return userInput;
		}
	}
}
