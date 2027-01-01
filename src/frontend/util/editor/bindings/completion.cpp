// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file completion.cpp
 * @brief Custom line-editor completion and pagination logic for CLI commands and device mapping.
 */

module isocmd.frontend.util.editor.bindings.completion;

import std;
import isocmd.frontend.util.editor.bindings.hotkeys;
import isocmd.backend.platform.posix;
import isocmd.frontend.util.editor.lineEditor;
import isocmd.backend.config.display;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.util.display.themes;
import isocmd.backend.write2usb.state.task;

/**
 * @brief Manages the repaint callback for the interactive settings editor.
 */
namespace SettingsEditorRepaint {
	std::function<void()> g_fn;

	/**
	 * @brief Registers or replaces the settings editor repaint callback.
	 *
	 * @param fn Callback to invoke when repainting is required.
	 */
	void set(std::function<void()> fn) {
		g_fn = std::move(fn);
	}

	/**
	 * @brief Retrieves the currently registered repaint callback.
	 * @return Constant reference to the callback, which may be empty.
	 */
	const std::function<void()>& get() { return g_fn; }
} // namespace SettingsEditorRepaint

static int current_page = 0;
static std::string last_common_prefix;

/**
 * @brief Filter command names or setting values before computing their common prefix.
 */
static std::vector<std::string> matchingValues(std::string_view text, const auto& values) {
	std::vector<std::string> matches;
	for (std::string_view value : values) {
		if (value.starts_with(text)) {
			matches.emplace_back(value);
		}
	}
	return editorCompletionMatches(std::move(matches));
}

/** @brief Offer search commands only where the current token allows them. */
std::vector<std::string> completeSpecialCommands(std::string_view text, int, int) {
	static constexpr std::string_view commands[]{"!clr", "!clr_paths", "!clr_filter", "*stats"};
	if (text.empty() || (text.front() != '!' && text.front() != '*')) {
		return {};
	}
	return matchingValues(text, commands);
}

/**
 * @brief Rebinds Esc to @c dismissCompletionListAndClearScreen while a completion list is shown.
 *
 * A first Esc after a completion list clears/repaints, and a second Esc
 * exits. This applies to every prompt that uses @c completePrompt, including
 * the Settings Editor's value prompt. @c dismissCompletionListAndClearScreen drops the
 * repaint snapshot before the screen is redrawn, so the Settings Editor's
 * repaint callback cannot redraw the list that is being dismissed.
 */
static void installCompletionEscapeBinding() {
	editorBindKeySequence("\033", dismissCompletionListAndClearScreen);
}

/**
 * @brief Rebinds Esc back to @c exit_handler.
 */
static void restoreDefaultEscapeBinding() {
	editorBindKeySequence("\033", exit_handler);
}

/**
 * @brief True while @c displayCompletionMatches is displaying a completion
 *        list for the current @c completePrompt() call.
 *
 * If the line editor inserts a common prefix while also displaying matches, the
 * subsequent @c clearScreenAndBuffer() call restores the default Esc
 * binding and, because this flag is set, preserves the repaint snapshot.
 * @c completePrompt() uses this flag to re-install the Esc hijack so the
 * first Esc still clears the list and the second exits.
 */
static bool list_shown_during_completion = false;

/**
 * Completion list display (helpers for displayCompletionMatches and
 * repaintCompletionListing)
 */

namespace {
	/** @brief Select how to display commands, setting values or file candidates. */
	enum class CompletionKind {
		Special,
		SettingValue,
		File
	};

	/** @brief Retain candidates and cursor position for completion list repaints. */
	struct CompletionSnapshot {
		std::vector<std::string> matches;

		CompletionKind kind;
		int count, page, cursor;
		std::size_t base;
	};

	std::optional<CompletionSnapshot> lastCompletion;

	/**
	 * @brief Choose command, setting or filesystem presentation for a completion list.
	 */
	CompletionKind classify(std::string_view first) {
		if (!first.empty() && std::string_view("!?*").contains(first.front())) {
			return CompletionKind::Special;
		}
		if (g_activeSettingValues && !g_activeSettingValues->empty()) {
			return CompletionKind::SettingValue;
		}
		return CompletionKind::File;
	}

	/**
	 * Keep the original byte budgets and extension preference.
	 */
	/**
	 * @brief Fit a match to its byte budget, retaining a short extension when possible.
	 */
	std::string truncateMatch(std::string_view text, std::size_t width) {
		if (text.size() <= width || width <= 3) {
			return std::string(text.substr(0, width));
		}
		const auto dot = text.rfind('.');
		const auto body = width - 3;
		const auto tail = dot != text.npos && dot && text.size() - dot < body ? text.size() - dot : body / 2;
		return std::string(text.substr(0, body - tail)) + "..." +
			std::string(text.substr(text.size() - tail));
	}

	/**
	 * Borrow the current snapshot for one paint. Classify directories once per
	 * paint and defer truncation and color output until a cell is visible.
	 */
	/** @brief Borrow a completion name and its style until the visible page is drawn. */
	struct Cell {
		std::string_view name;
		const char* color;
		bool directory = false;

		/**
		 * @brief Return the capped display length including a directory marker.
		 */
		int measured() const {
			return static_cast<int>(std::min<std::size_t>(name.size(), directory ? 999 : 1000)) + directory;
		}

		/**
		 * @brief Print a fitted completion cell with its color, suffix and optional column padding.
		 */
		void print(int width, bool pad) const {
			const bool slash = directory && width >= 2;
			const auto text = truncateMatch(name, width - slash);
			std::printf("%s%s%s%s", color, text.c_str(), slash ? "/" : "", UI::Palette::Reset.data());
			if (pad) {
				std::printf("%*s", width + 4 - static_cast<int>(text.size()) - slash, "");
			}
		}
	};

	/**
	 * @brief Resolve one completion's relative name, color and directory status for this frame.
	 */
	Cell cellFor(const CompletionSnapshot& view, int index, const UI::Theme& rc) {
		const auto& match = view.matches[index];
		if (view.kind == CompletionKind::SettingValue) {
			return {match, UI::Palette::BoldReset.c_str()};
		}
		if (view.kind == CompletionKind::Special) {
			const bool special = !match.empty() && std::string_view("!?*").contains(match.front());
			return {match, !special ? UI::Palette::Reset.data() : match.front() == '!' ? rc.warning.data() : rc.completionAction.data()};
		}
		posix::Stat st;
		const bool dir = posix::stat(match.c_str(), &st) == 0 && posix::isDirectory(st.st_mode);
		return {std::string_view(match).substr(std::min(view.base, match.size())), dir ? rc.accent.data() : UI::Palette::DimGray.data(),
			dir};
	}

	/**
	 * @brief Query the requested terminal dimension and use the fallback if both outputs fail.
	 */
	int dimension(unsigned short posix::winsize::* field, int fallback) {
		for (int fd : {posix::kSTDOUT_FILENO, posix::kSTDERR_FILENO}) {
			posix::winsize w{};
			if (posix::ioctl(fd, posix::kTIOCGWINSZ, &w) != -1 && w.*field) {
				return w.*field;
			}
		}
		return fallback;
	}

	/** @brief Describe the visible range of candidates excluding the common prefix. */
	struct Page {
		int number, pages, first, count;

		/**
		 * @brief Compute the visible match range, excluding the common prefix at index zero.
		 */
		explicit Page(const CompletionSnapshot& view) {
			const int limit =
				GlobalState::ITEMS_PER_PAGE > 0 && GlobalState::ITEMS_PER_PAGE < std::size_t(view.count)
				? static_cast<int>(GlobalState::ITEMS_PER_PAGE)
				: view.count;
			pages = 1 + (view.count - 1) / limit;
			number = view.page < pages ? view.page : 0;
			first = number * limit + 1; // matches[0] holds the common prefix
			count = std::min(limit, view.count - first + 1);
		}
	};

	/** @brief Store the column layout calculated for the current terminal width. */
	struct Grid {
		int width, columns, rows, space;
	};

	/**
	 * @brief Fit the completion columns and rows into the space below the cursor.
	 */
	Grid layout(const CompletionSnapshot& view, const Page& page, int desired, int cursor, int height) {
		const int usable = std::max(1, dimension(&posix::winsize::ws_col, 80) - 1);
		const int width = std::min(desired, usable);
		const int columns = page.count <= 4 ? 1 : std::min(4, (usable + 4) / (width + 4));
		const int space = cursor > 0 ? height - cursor - 1 : std::numeric_limits<int>::max();
		const int overhead = (view.count > 1 ? 3 : 0) + (page.pages > 1 ? 2 : 0);
		const int rows = std::min((page.count + columns - 1) / columns, std::max(0, space - overhead));

		return {width, columns, rows, space};
	}

	/**
	 * @brief Print the completion heading when it fits and report whether it consumed space.
	 */
	bool printHeader(const CompletionSnapshot& view, const Page& page, const UI::Theme& rc,
		int space) {
		const bool header = view.count > 1 && space >= 3;
		if (header) {
			constexpr const char* labels[] = {"CMD Completion Matches", "Value Completion Matches",
				"Tab Completion Matches"};
			std::printf("\n%s%s", rc.heading.data(), labels[static_cast<int>(view.kind)]);
			if (page.pages > 1) {
				std::printf(" [page %d/%d%s]", view.page + 1, page.pages, rc.heading.data());
			}
			std::printf(":%s\n\n", UI::Palette::Reset.data());
		}
		return header;
	}

	/**
	 * @brief Paint the visible completion grid without moving the input cursor and return the
	 * page count.
	 */
	int renderListing(const CompletionSnapshot& view, int cursor) {
		const Page page(view);
		const int height = dimension(&posix::winsize::ws_row, 24);
		if (cursor >= height) {
			std::fflush(posix::outputStream());
			return page.pages;
		}
		const auto rc = getTheme();
		std::vector<Cell> cells;
		cells.reserve(page.count);
		int desired = 8;
		for (int i = 0; i < page.count; ++i) {
			const auto& cell = cells.emplace_back(cellFor(view, page.first + i, rc));
			desired = std::max(desired, cell.measured() + 2);
		}
		const auto [width, columns, rows, space] = layout(view, page, desired, cursor, height);

		// Restore terminal wrapping on every exit from completion rendering.
		struct WrapGuard {
			// Re-enable terminal line wrapping and flush the control sequence.
			~WrapGuard() {
				std::printf("\033[?7h");
				std::fflush(posix::outputStream());
			}
		} wrap;

		std::printf("\033[?7l");
		std::fflush(posix::outputStream());
		std::printf("\033[s\033[J\r\n");
		const bool header = printHeader(view, page, rc, space);
		const int visible = std::min(page.count, rows * columns);
		for (int row = 0; row < rows; ++row) {
			for (int i = row; i < visible; i += rows) {
				cells[i].print(width, i + rows < rows * columns && i < visible - 1);
			}
			std::printf("\033[0m\r\n");
		}
		if (page.pages > 1 && space - (header ? 3 : 0) - rows >= 2) {
			std::printf("\n%s[%d/%d matches — press %sTab%s for next page]%s\n", rc.heading.data(),
				page.first + page.count - 1, view.count, rc.completionHint.data(), rc.heading.data(), UI::Palette::Reset.data());
		}
		std::printf("\033[u");
		std::fflush(posix::outputStream());
		return page.pages;
	}
} // namespace

/**
 * @brief Redraw the saved completion page at the current cursor position without advancing it.
 */
void repaintCompletionListing() {
	if (!lastCompletion) {
		return;
	}
	const int row = editorQueryCursorRow();
	renderListing(*lastCompletion, row > 0 ? row : lastCompletion->cursor);
}

void displayCompletionMatches(std::vector<std::string> matches, int count, int) {
	if (count <= 0 || matches.size() <= static_cast<std::size_t>(count)) {
		return;
	}
	const auto cursor = editorQueryCursorRow();
	list_shown_during_completion = true;
	installCompletionEscapeBinding();
	const auto kind = classify(matches[1]);
	if (last_common_prefix != matches.front()) {
		current_page = 0;
		last_common_prefix = matches.front().substr(0, 1023);
	}
	const auto base = kind == CompletionKind::File ? matches[1].rfind('/') + 1 : 0;
	lastCompletion.emplace(std::move(matches), kind, count, current_page, cursor, base);
	const int pages = renderListing(*lastCompletion, cursor);
	if (pages > 1 && ++current_page >= pages) {
		current_page = 0;
	}
}

CompleterData g_completerData = {nullptr, nullptr};

/**
 * Settings-Value Tab Completion
 */

std::vector<std::string> completeSettingValue(std::string_view text, int, int) {
	if (!g_activeSettingValues || g_activeSettingValues->empty()) {
		return {};
	}
	editorCompletionHandled = 1;
	editorCompletionAppendCharacter = ' ';
	return matchingValues(text, *g_activeSettingValues);
}

/**
 * @brief Completed mappings outside the token currently being edited.
 */
struct MappingAssignments {
	std::vector<bool> mapped;
	std::vector<std::string> used;

	/**
	 * @brief All nonempty tokens outside the current token are valid.
	 */
	bool valid = true;
};

/**
 * @brief Records a complete mapping to a discovered device, ignoring invalid or duplicate pairs.
 *
 * @param token Semicolon-delimited mapping token.
 * @param assignments Assigned ISO indices and device paths.
 * @return True if the mapping was recorded.
 */
static bool recordMapping(std::string_view token, MappingAssignments& assignments) {
	const auto sep = token.find('>');
	if (sep == std::string_view::npos) {
		return false;
	}
	const auto indexText = trimMappingPart(token.substr(0, sep));
	if (indexText.empty()) {
		return false;
	}
	std::size_t index = 0;
	const auto [end, ec] = std::from_chars(indexText.data(), indexText.data() + indexText.size(), index);
	if (ec != std::errc{} || end != indexText.data() + indexText.size() || index == 0 || index > assignments.mapped.size()) {
		return false;
	}

	std::string device(trimMappingPart(token.substr(sep + 1)));
	if (!device.starts_with("/dev/")) {
		return false;
	}
	const auto& devices = *g_completerData.usbDevices;
	if (std::find(devices.begin(), devices.end(), device) == devices.end()) {
		std::error_code error;
		device = std::filesystem::canonical(device, error).string();
		if (error || std::find(devices.begin(), devices.end(), device) == devices.end()) {
			return false;
		}
	}
	if (std::find(assignments.used.begin(), assignments.used.end(), device) != assignments.used.end()) {
		return false;
	}
	assignments.mapped[index - 1] = true;
	assignments.used.push_back(std::move(device));
	return true;
}

/**
 * @brief Collects assignments on either side of the current completion token.
 *
 * @param line Full editor buffer.
 * @param start Byte offset of the current token.
 * @return Existing valid assignments, excluding the token being edited.
 */
static MappingAssignments collectMappingAssignments(std::string_view line, std::size_t start) {
	MappingAssignments assignments;
	if (!g_completerData.sortedIsos || !g_completerData.usbDevices) {
		return assignments;
	}
	assignments.mapped.resize(g_completerData.sortedIsos->size());
	for (std::size_t pos = 0; pos < line.size();) {
		const auto sep = line.find(';', pos);
		const auto finish = sep == std::string_view::npos ? line.size() : sep;
		if (start < pos || start > finish) {
			const auto token = trimMappingPart(line.substr(pos, finish - pos));
			if (!token.empty() && !recordMapping(token, assignments)) {
				assignments.valid = false;
			}
		}
		if (sep == std::string_view::npos) {
			break;
		}
		pos = sep + 1;
	}
	return assignments;
}

/**
 * @brief Appends the only remaining ISO/device pair after a complete final token.
 *
 * @param text Current mapping token, preserved verbatim in the replacement.
 * @param assignments Completed mappings outside the current token.
 * @return A unique replacement including the separator, or no match if ambiguous.
 */
static std::vector<std::string> appendRemainingMapping(std::string_view text, MappingAssignments assignments) {
	if (!assignments.valid || !g_completerData.usbDevices || !recordMapping(text, assignments)) {
		return {};
	}
	const auto& devices = *g_completerData.usbDevices;
	if (std::count(assignments.mapped.begin(), assignments.mapped.end(), false) != 1 ||
		assignments.used.size() + 1 != devices.size()) {
		return {};
	}

	const auto iso = std::find(assignments.mapped.begin(), assignments.mapped.end(), false);
	const auto device = std::find_if(devices.begin(), devices.end(), [&](const auto& path) {
		return std::find(assignments.used.begin(), assignments.used.end(), path) == assignments.used.end();
	});
	if (device == devices.end()) {
		return {};
	}

	editorCompletionAppendCharacter = '\0';
	return {std::string(text) + ";" + std::to_string(iso - assignments.mapped.begin() + 1) + ">" + *device};
}

/**
 * @brief Suppress completion if every candidate already matches at the cursor.
 */
static std::vector<std::string> mappingMatches(std::vector<std::string> options, std::string_view line,
	int start) {
	if (std::ranges::all_of(options,
			[&](const auto& value) { return line.compare(start, value.size(), value) == 0; })) {
		return {};
	}
	editorCompletionAppendCharacter = '\0';
	return editorCompletionMatches(std::move(options));
}

/**
 * @brief Offer eligible source indices for the current USB mapping token.
 */
static std::vector<std::string> completeIsoIndex(std::string_view text, int start, std::string_view line,
	const MappingAssignments& assignments) {
	if (!g_completerData.sortedIsos) {
		return {};
	}
	std::vector<std::string> options;
	const bool preferUnused =
		text.empty() && std::ranges::find(assignments.mapped, false) != assignments.mapped.end();
	for (std::size_t i = 0; i < g_completerData.sortedIsos->size(); ++i) {
		if (preferUnused && assignments.mapped[i]) {
			continue;
		}
		auto option = std::to_string(i + 1) + ">";
		if (option.starts_with(text)) {
			options.push_back(std::move(option));
		}
	}
	return mappingMatches(std::move(options), line, start);
}

/**
 * @brief Offer available target devices for the current source index.
 */
static std::vector<std::string> completeUsbDevice(std::string_view text, int start, std::string_view line,
	const MappingAssignments& assignments) {
	if (!g_completerData.usbDevices) {
		return {};
	}
	const auto sep = text.rfind('>');
	const auto offset = sep == text.npos ? 0 : sep + 1;
	const std::string prefix(text.substr(0, offset));
	std::vector<std::string> options;
	for (const auto& dev : *g_completerData.usbDevices) {
		if (dev.starts_with(text.substr(offset)) &&
			std::ranges::find(assignments.used, dev) == assignments.used.end()) {
			options.push_back(prefix + dev);
		}
	}
	return mappingMatches(std::move(options), line, start);
}

/** @brief Keep index completion separate from device completion after the mapping separator. */
std::vector<std::string> completeUsbMapping(std::string_view text, int start, int end) {
	resetLineEditorPagination();
	editorCompletionHandled = 1;

	const std::string_view full_line(editorLineBuffer);

	const auto assignments = collectMappingAssignments(full_line, start);
	if (text.empty() && g_completerData.usbDevices && !assignments.used.empty() &&
		assignments.used.size() == g_completerData.usbDevices->size()) {
		return {};
	}

	if (text.contains('>')) {
		if (static_cast<std::size_t>(end) == full_line.size()) {
			auto remaining = appendRemainingMapping(text, assignments);
			if (!remaining.empty()) {
				return remaining;
			}
		}
		return completeUsbDevice(text, start, full_line, assignments);
	}

	auto matches = completeIsoIndex(text, start, full_line, assignments);
	// Once the ISO index is unambiguous, complete the device in the same Tab.
	// Keep the index-only match when there are no available devices.
	if (matches.size() == 1) {
		auto devices = completeUsbDevice(matches.front(), start, full_line, assignments);
		if (!devices.empty()) {
			return devices;
		}
	}
	return matches;
}

/**
 * @brief Completes USB mappings on every Tab, including consecutive presses.
 * Mapping prompts do not display completion listings.
 */
int completeMappingPrompt(int, int) {
	editorCompletionAppendCharacter = '\0';
	return editorCompleteInternal('\t');
}

/** @brief Invalidate the repaint snapshot together with the completion page. */
void resetLineEditorPagination() {
	current_page = 0;
	last_common_prefix.clear();
	lastCompletion.reset();
}

/** @brief Repaint before invalidating the snapshot so the settings hook can redraw its listing. */
int clearScreenAndBuffer(int, int) {
	if (SettingsEditorRepaint::g_fn) {
		SettingsEditorRepaint::g_fn();
		std::cout << "\n";
	} else {
		clearScrollBuffer();
	}
	std::fflush(posix::outputStream());
	editorForcedUpdateDisplay();

	current_page = 0;
	last_common_prefix.clear();

	// Preserve the snapshot when completePrompt() is refreshing a listing
	// after the line editor inserted a common prefix. It is needed for future
	// terminal-resize repaints.
	//
	// Ordinary screen clears invalidate the snapshot. Explicit dismissal
	// clears it before reaching this function via dismissCompletionListAndClearScreen().
	if (!list_shown_during_completion) {
		lastCompletion.reset();
	}

	// Always restore the default Esc binding when clearing. If a completion
	// list is currently visible, completePrompt() re-installs the hijack
	// right after this returns (tracked by list_shown_during_completion), so
	// the first Esc still clears the list and the second exits.
	restoreDefaultEscapeBinding();

	if (RetainAndRestoreLineEditorBuffer::g_editorCompletionMode == 1) {
		RetainAndRestoreLineEditorBuffer::stashCompletionInput();

		editorReplaceLine("");
		editorDone = 1;
		RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = 0;
	}

	return 0;
}

int dismissCompletionListAndClearScreen(int a, int b) {
	lastCompletion.reset();
	return clearScreenAndBuffer(a, b);
}

/**
 * @brief Append a slash when the active editor buffer names a directory.
 */
static void finishDirectory() {
	if (editorCursor != editorBufferEnd || !editorBufferEnd || editorLineBuffer[editorBufferEnd - 1] == '/') {
		return;
	}
	posix::Stat st;
	if (posix::stat(editorLineBuffer, &st) == 0 && posix::isDirectory(st.st_mode)) {
		editorCursor = editorBufferEnd;
		editorInsertText("/");
	}
}

/**
 * @brief Repeated Tab requests a listing. Preserve a new listing when redrawing an inserted prefix.
 */
int completePrompt(int, int) {
	const bool had_previous_listing = lastCompletion.has_value();

	// Start a fresh completion attempt.
	list_shown_during_completion = false;
	lastCompletion.reset();
	restoreDefaultEscapeBinding();

	editorCompletionAppendCharacter = '\0';

	const int old_point = editorCursor;
	const std::string old_text = editorCopyText(0, editorBufferEnd);

	const int ret = editorCompleteInternal(editorLastCommand == completePrompt ? '?' : '!');
	const std::string_view updated(editorLineBuffer ? editorLineBuffer : "", editorBufferEnd);
	const bool changed = editorCursor != old_point || old_text != updated;

	if (changed) {
		finishDirectory();
	}

	if (changed || (had_previous_listing && !list_shown_during_completion)) {
		clearScreenAndBuffer(0, 0);

		// The redraw restores the default Esc binding. Reinstate the
		// completion-list binding only if this attempt displayed a list.
		if (list_shown_during_completion) {
			installCompletionEscapeBinding();
		}
	}

	list_shown_during_completion = false;

	return ret;
}

/** @brief Delay input restoration until the editor startup hook runs. */
void restoreLineEditorBuffer() {
	editorBindKey('\f', clearScreenAndBuffer);
	editorBindKey('\t', completePrompt);

	prepareCompletionInputRestore();
}
