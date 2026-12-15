// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file promptCompletion.cpp
 * @brief Custom line-editor completion and pagination logic for CLI commands and device mapping.
 */

module isocmd.input.lineEditor.promptCompletion;

import std;
import isocmd.platform.posix;
import isocmd.input.lineEditor.lineEditor;
import isocmd.settings.paginationState;
import isocmd.input.terminalControl;
import isocmd.ui.display.themes;
import isocmd.write2usb.util.writeState;

/**
 * @brief Retains pending editor input across prompt redraws and restoration.
 */
namespace RetainAndRestoreLineEditorBuffer {
	std::string g_editorPendingText = "";
}

/**
 * @brief Clears retained editor input on scope exit.
 *
 * Prevents pending text from leaking into subsequent input sessions.
 */
PendingLineEditorTextClearGuard::~PendingLineEditorTextClearGuard() {

	RetainAndRestoreLineEditorBuffer::g_editorPendingText.clear();

}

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
}

static int current_page = 0;
static std::string last_common_prefix;

/**
 * @brief List of available special commands for completion.
 */
const char* special_cmds[] = {
	"!clr", "!clr_paths", "!clr_filter", "*stats",
	nullptr
};

/**
 * @brief Collects matching special commands when a trigger is present.
 *
 * Trigger characters are @c '!' and @c '*' at the start of the current word.
 * This entry point deliberately does @b not set
 * @c editorCompletionHandled; when no trigger is present it returns
 * an empty vector so the line editor falls back to its default
 * filename completion. This is the opposite of
 * @c completeSettingValue(), which suppresses the default.
 *
 * @param text The partial text.
 * @param start Start index in line buffer (unused).
 * @param end End index in line buffer (unused).
 * @return Vector of matches (empty if no match).
 */
std::vector<std::string> completeSpecialCommands(std::string_view text, int start, int end) {

	(void)start;
	(void)end;

	if (text.empty() || (text.front() != '!' && text.front() != '*')) return {};
	std::vector<std::string> candidates;
	for (const char* name : special_cmds) {
		if (name && std::string_view(name).starts_with(text)) candidates.emplace_back(name);
	}
	return editorCompletionMatches(std::move(candidates));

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

//=============================================================================
// Completion list display (helpers for displayCompletionMatches and
// repaintCompletionListing)
//=============================================================================

namespace {

	enum class CompletionKind {
		Special,
		SettingValue,
		File
	};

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

		if (!first.empty() && std::string_view("!?*").contains(first.front()))
			return CompletionKind::Special;
		if (g_activeSettingValues && !g_activeSettingValues->empty())
			return CompletionKind::SettingValue;
		return CompletionKind::File;

	}

	// Keep the original byte budgets and extension preference.
	/**
	 * @brief Fit a match to its byte budget, retaining a short extension when possible.
	 */
	std::string truncateMatch(std::string_view text, std::size_t width) {

		if (text.size() <= width || width <= 3) return std::string(text.substr(0, width));
		const auto dot = text.rfind('.');
		const auto body = width - 3;
		const auto tail = dot != text.npos && dot && text.size() - dot < body ? text.size() - dot : body / 2;
		return std::string(text.substr(0, body - tail)) + "..." +
			std::string(text.substr(text.size() - tail));

	}

	// Borrow the current snapshot for one paint. Classify directories once per
	// paint and defer truncation and color output until a cell is visible.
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
		void print(int width, bool pad, const LineEditorColors& rc) const {

			const bool slash = directory && width >= 2;
			const auto text = truncateMatch(name, width - slash);
			std::printf("%s%s%s%s", color, text.c_str(), slash ? "/" : "", rc.reset);
			if (pad)
				std::printf("%*s", width + 4 - static_cast<int>(text.size()) - slash, "");

		}
	};

	/**
	 * @brief Resolve one completion's relative name, color and directory status for this frame.
	 */
	Cell cellFor(const CompletionSnapshot& view, int index, const LineEditorColors& rc) {

		const auto& match = view.matches[index];
		if (view.kind == CompletionKind::SettingValue)
			return {match, UI::Palette::BoldReset.c_str()};
		if (view.kind == CompletionKind::Special) {
			const bool special = !match.empty() && std::string_view("!?*").contains(match.front());
			return {match, !special ? rc.reset : match.front() == '!' ? rc.warning : rc.accent};
		}
		posix::Stat st;
		const bool dir = posix::stat(match.c_str(), &st) == 0 && posix::isDirectory(st.st_mode);
		return {std::string_view(match).substr(std::min(view.base, match.size())), dir ? rc.dir : rc.file,
			dir};

	}

	/**
	 * @brief Query the requested terminal dimension and use the fallback if both outputs fail.
	 */
	int dimension(unsigned short posix::winsize::* field, int fallback) {

		for (int fd : {posix::kSTDOUT_FILENO, posix::kSTDERR_FILENO}) {
			posix::winsize w{};
			if (posix::ioctl(fd, posix::kTIOCGWINSZ, &w) != -1 && w.*field) return w.*field;
		}
		return fallback;

	}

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
	bool printHeader(const CompletionSnapshot& view, const Page& page, const LineEditorColors& rc,
		int space) {

		const bool header = view.count > 1 && space >= 3;
		if (header) {
			constexpr const char* labels[] = {"CMD Completion Matches", "Value Completion Matches",
				"Tab Completion Matches"};
			std::printf("\n%s%s", rc.label, labels[static_cast<int>(view.kind)]);
			if (page.pages > 1)
				std::printf(" [page %d/%d%s]", view.page + 1, page.pages, rc.label);
			std::printf(":%s\n\n", rc.reset);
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
		const auto rc = resolveLineEditorTheme();
		std::vector<Cell> cells;
		cells.reserve(page.count);
		int desired = 8;
		for (int i = 0; i < page.count; ++i) {
			const auto& cell = cells.emplace_back(cellFor(view, page.first + i, rc));
			desired = std::max(desired, cell.measured() + 2);
		}
		const auto [width, columns, rows, space] = layout(view, page, desired, cursor, height);

		struct WrapGuard {
			/**
			 * @brief Re-enable terminal line wrapping and flush the control sequence.
			 */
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
			for (int i = row; i < visible; i += rows)
				cells[i].print(width, i + rows < rows * columns && i < visible - 1, rc);
			std::printf("\033[0m\r\n");
		}
		if (page.pages > 1 && space - (header ? 3 : 0) - rows >= 2)
			std::printf("\n%s[%d/%d matches — press %sTab%s for next page]%s\n", rc.label,
				page.first + page.count - 1, view.count, rc.hint, rc.label, rc.reset);
		std::printf("\033[u");
		std::fflush(posix::outputStream());
		return page.pages;

	}
}

/**
 * @brief Redraw the saved completion page at the current cursor position without advancing it.
 */
void repaintCompletionListing() {

	if (!lastCompletion) return;
	const int row = editorQueryCursorRow();
	renderListing(*lastCompletion, row > 0 ? row : lastCompletion->cursor);

}

/**
 * @brief Capture the matches, display the current page and advance the next Tab action.
 */
void displayCompletionMatches(const std::vector<std::string>& matches, int count, int /*maxLength*/) {

	if (count <= 0 || matches.size() <= static_cast<std::size_t>(count)) return;
	const auto cursor = editorQueryCursorRow();
	list_shown_during_completion = true;
	installCompletionEscapeBinding();
	const auto kind = classify(matches[1]);
	if (last_common_prefix != matches.front()) {
		current_page = 0;
		last_common_prefix = matches.front().substr(0, 1023);
	}
	const auto base = kind == CompletionKind::File ? matches[1].rfind('/') + 1 : 0;
	lastCompletion.emplace(matches, kind, count, current_page, cursor, base);
	const int pages = renderListing(*lastCompletion, cursor);
	if (pages > 1 && ++current_page >= pages)
		current_page = 0;

}

CompleterData g_completerData = {nullptr, nullptr};

//=============================================================================
// Settings-Value Tab Completion
//=============================================================================

/**
 * @brief Completion entry for the Settings Editor.
 *
 * Mirrors @c completeSpecialCommands in shape, but differs in two
 * deliberate ways: it sets @c editorCompletionHandled = 1 (so the line editor
 * does not fall back to filename completion on this prompt) and forces the
 * append character to a single space. When matches exist, the line editor hands the
 * list to @c displayCompletionMatches (installed as
 * @c editorCompletionDisplayHook by @c restoreLineEditor), so pagination,
 * colors, column layout, resize repaints and the Esc handling (first Esc
 * clears the list, second Esc exits) all behave exactly like the search prompt.
 *
 * @note The candidate list @c g_activeSettingValues is populated/cleared by
 *       the Settings Editor (see @c editSetting / the scope guard in
 *       settingsEditor.cpp); this function only consumes it.
 */
std::vector<std::string> completeSettingValue(std::string_view text, int /*start*/, int /*end*/) {

	if (!g_activeSettingValues || g_activeSettingValues->empty()) return {};
	editorCompletionHandled = 1;
	editorCompletionAppendCharacter = ' ';
	std::vector<std::string> candidates;
	for (const auto& value : *g_activeSettingValues)
		if (value.starts_with(text)) candidates.push_back(value);
	return editorCompletionMatches(std::move(candidates));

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
 * @brief Removes the same surrounding whitespace accepted by the mapping parser.
 */
static std::string_view trimMappingPart(std::string_view part) {

	constexpr std::string_view whitespace = " \t\n\r\f\v";
	const auto first = part.find_first_not_of(whitespace);
	if (first == std::string_view::npos) return {};
	return part.substr(first, part.find_last_not_of(whitespace) - first + 1);

}

/**
 * @brief Records a complete mapping to a discovered device, ignoring invalid or duplicate pairs.
 *
 * @param token Semicolon-delimited mapping token.
 * @param assignments Assigned ISO indices and device paths.
 * @return True if the mapping was recorded.
 */
static bool recordMapping(std::string_view token, MappingAssignments& assignments) {

	const auto sep = token.find('>');
	if (sep == std::string_view::npos) return false;
	const auto indexText = trimMappingPart(token.substr(0, sep));
	if (indexText.empty()) return false;
	std::size_t index = 0;
	const auto [end, ec] = std::from_chars(indexText.data(), indexText.data() + indexText.size(), index);
	if (ec != std::errc{} || end != indexText.data() + indexText.size() || index == 0 || index > assignments.mapped.size()) return false;

	std::string device(trimMappingPart(token.substr(sep + 1)));
	if (!device.starts_with("/dev/")) return false;
	const auto& devices = *g_completerData.usbDevices;
	if (std::find(devices.begin(), devices.end(), device) == devices.end()) {
		std::error_code error;
		device = std::filesystem::canonical(device, error).string();
		if (error || std::find(devices.begin(), devices.end(), device) == devices.end()) return false;
	}
	if (std::find(assignments.used.begin(), assignments.used.end(), device) != assignments.used.end()) return false;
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
	if (!g_completerData.sortedIsos || !g_completerData.usbDevices) return assignments;
	assignments.mapped.resize(g_completerData.sortedIsos->size());
	for (std::size_t pos = 0; pos < line.size();) {
		const auto sep = line.find(';', pos);
		const auto finish = sep == std::string_view::npos ? line.size() : sep;
		if (start < pos || start > finish) {
			const auto token = trimMappingPart(line.substr(pos, finish - pos));
			if (!token.empty() && !recordMapping(token, assignments)) assignments.valid = false;
		}
		if (sep == std::string_view::npos) break;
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

	if (!assignments.valid || !g_completerData.usbDevices || !recordMapping(text, assignments)) return {};
	const auto& devices = *g_completerData.usbDevices;
	if (std::count(assignments.mapped.begin(), assignments.mapped.end(), false) != 1 ||
		assignments.used.size() + 1 != devices.size()) return {};

	const auto iso = std::find(assignments.mapped.begin(), assignments.mapped.end(), false);
	const auto device = std::find_if(devices.begin(), devices.end(), [&](const auto& path) {
		return std::find(assignments.used.begin(), assignments.used.end(), path) == assignments.used.end();
	});
	if (device == devices.end()) return {};

	editorCompletionAppendCharacter = '\0';
	return {std::string(text) + ";" + std::to_string(iso - assignments.mapped.begin() + 1) + ">" + *device};

}

/**
 * @brief Suppress completion if every candidate already matches at the cursor.
 */
static std::vector<std::string> mappingMatches(std::vector<std::string> options, const std::string& line,
	int start) {
	if (std::ranges::all_of(options,
			[&](const auto& value) { return line.compare(start, value.size(), value) == 0; }))
		return {};
	editorCompletionAppendCharacter = '\0';
	return editorCompletionMatches(std::move(options));
}

/**
 * @brief Offer eligible source indices for the current USB mapping token.
 */
static std::vector<std::string> completeIsoIndex(std::string_view text, int start, const std::string& line,
	const MappingAssignments& assignments) {

	if (!g_completerData.sortedIsos) return {};
	std::vector<std::string> options;
	const bool preferUnused =
		text.empty() && std::ranges::find(assignments.mapped, false) != assignments.mapped.end();
	for (std::size_t i = 0; i < g_completerData.sortedIsos->size(); ++i) {
		if (preferUnused && assignments.mapped[i]) continue;
		auto option = std::to_string(i + 1) + ">";
		if (option.starts_with(text))
			options.push_back(std::move(option));
	}
	return mappingMatches(std::move(options), line, start);

}

/**
 * @brief Offer available target devices for the current source index.
 */
static std::vector<std::string> completeUsbDevice(std::string_view text, int start, const std::string& line,
	const MappingAssignments& assignments) {

	if (!g_completerData.usbDevices) return {};
	const auto sep = text.rfind('>');
	const auto offset = sep == text.npos ? 0 : sep + 1;
	const std::string prefix(text.substr(0, offset));
	std::vector<std::string> options;
	for (const auto& dev : *g_completerData.usbDevices) {
		if (dev.starts_with(text.substr(offset)) &&
			std::ranges::find(assignments.used, dev) == assignments.used.end())
			options.push_back(prefix + dev);
	}
	return mappingMatches(std::move(options), line, start);

}

/**
 * @brief Callback for the line editor to handle ISO-to-USB mapping completions.
 *
 * Resets pagination state and the completion repaint snapshot via @c resetLineEditorPagination, suppresses the line editor's default
 * filename completion, then dispatches to the ISO-index or USB-device handler
 * depending on whether the current word contains a '>' separator. A unique
 * ISO-index match continues directly into device completion in the same Tab.
 * Empty tokens prefer unmapped ISOs, and devices already assigned elsewhere
 * are excluded. At the end of a complete mapping, Tab appends a separator
 * and the final pair when exactly one ISO and device remain unassigned.
 * Explicit indices may still be mapped to multiple devices.
 *
 * @param text The partial text currently being completed.
 * @param start Start index of the current word in the line buffer.
 * @param end End index of the current word in the line buffer.
 * @return Vector of matches (empty if no match).
 */
std::vector<std::string> completeUsbMapping(std::string_view text, int start, int end) {

	resetLineEditorPagination();
	editorCompletionHandled = 1;

	std::string current_word(editorLineBuffer + start, end - start);
	std::string full_line(editorLineBuffer);

	const auto assignments = collectMappingAssignments(full_line, start);
	if (text.empty() && g_completerData.usbDevices && !assignments.used.empty() &&
		assignments.used.size() == g_completerData.usbDevices->size()) return {};

	bool is_device_completion = (current_word.find('>') != std::string::npos);

	if (is_device_completion) {
		if (static_cast<std::size_t>(end) == full_line.size()) {
			auto remaining = appendRemainingMapping(text, assignments);
			if (!remaining.empty()) return remaining;
		}
		return completeUsbDevice(text, start, full_line, assignments);
	}

	auto matches = completeIsoIndex(text, start, full_line, assignments);
	// Once the ISO index is unambiguous, complete the device in the same Tab.
	// Keep the index-only match when there are no available devices.
	if (matches.size() == 1) {
		auto devices = completeUsbDevice(matches.front(), start, full_line, assignments);
		if (!devices.empty()) return devices;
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

/**
 * @brief Resets the completion-list pagination state and clears the saved repaint snapshot.
 *
 * Clears the current page counter, the cached common prefix used to
 * detect the start of a new completion session, and the saved completion
 * repaint snapshot (@c lastCompletion).
 *
 * This is the callable form of a reset that is also performed inline elsewhere
 * in this file: @c completeUsbMapping resets all three at the start of each
 * completion attempt, @c completePrompt clears the snapshot at the start of each
 * attempt, and @c clearScreenAndBuffer resets the page and prefix (and the
 * snapshot, unless a list was just shown during completion). External callers,
 * such as the Settings Editor's per-setting loop, call this function so a
 * snapshot from a previous prompt can never be repainted on a different screen.
 */
void resetLineEditorPagination() {

	current_page = 0;
	last_common_prefix.clear();
	lastCompletion.reset();
}

/**
 * @brief Dummy function to intercept and disable specific keypresses in the line editor.
 * @return Always 0.
 */
int ignoreEditorKeybinding(int, int) { return 0; }

/**
 * @brief Clears the terminal screen, redraws the prompt, resets pagination state,
 *        and (usually) clears the saved completion repaint snapshot.
 *
 * If a Settings Editor body-repaint hook is installed
 * (@c SettingsEditorRepaint::g_fn), the editor's own draw lambda is invoked
 * instead of @c clearScrollBuffer so the header/value/description/footer are
 * repainted along with the prompt. Otherwise the scrollback is cleared. Line editor
 * is then asked to redraw, the page counter and cached common prefix are reset,
 * and the default Esc binding is restored via @c restoreDefaultEscapeBinding.
 *
 * The completion snapshot (@c lastCompletion) is cleared only when
 * @c list_shown_during_completion is false. When @c completePrompt calls this
 * function after the line editor inserted a common prefix and also displayed a list,
 * the snapshot is deliberately preserved so the repaint hook can redraw the list
 * and later terminal resizes can repaint it. @c completePrompt re-installs the
 * Esc hijack right after this returns.
 *
 * @note The snapshot is cleared (when it is) only AFTER the repaint hook runs.
 *       A caller that wants a visible completion list dismissed (Esc, or Ctrl+L
 *       in the Settings Editor) must drop the snapshot first; use
 *       @c dismissCompletionListAndClearScreen for that.
 *
 * When @c RetainAndRestoreLineEditorBuffer::g_editorCompletionMode is active, the
 * current input line is captured, the line editor is forced to exit its loop, and the
 * completion mode flag is cleared so a subsequent loop iteration can restore
 * the buffer cleanly.
 *
 * Both key-handler parameters are unused.
 * @return Always 0.
 */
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
	if (!list_shown_during_completion)
		lastCompletion.reset();

	// Always restore the default Esc binding when clearing. If a completion
	// list is currently visible, completePrompt() re-installs the hijack
	// right after this returns (tracked by list_shown_during_completion), so
	// the first Esc still clears the list and the second exits.
	restoreDefaultEscapeBinding();

	const std::string new_text = editorCopyText(0, editorBufferEnd);

	if (RetainAndRestoreLineEditorBuffer::g_editorCompletionMode == 1) {
		RetainAndRestoreLineEditorBuffer::g_editorPendingText = new_text;

		editorReplaceLine("");
		editorDone = 1;
		RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = 0;
	}

	return 0;

}

/**
 * @brief Clears the screen and dismisses any visible completion list.
 *
 * Drops the repaint snapshot first, then delegates to
 * @c clearScreenAndBuffer. Without this, the Settings Editor's repaint
 * callback (invoked by @c clearScreenAndBuffer via
 * @c SettingsEditorRepaint::g_fn) would call @c repaintCompletionListing()
 * while the snapshot is still valid and redraw the very list being dismissed.
 *
 * Bound to Esc while a list is shown (see @c installCompletionEscapeBinding) and to
 * Ctrl+L in the Settings Editor's value prompt. The search prompt keeps
 * @c clearScreenAndBuffer on Ctrl+L, since its repaint path never goes
 * through @c g_fn.
 *
 * @param a Unused numeric argument, forwarded.
 * @param b Unused invoking key, forwarded.
 * @return Always 0.
 */
int dismissCompletionListAndClearScreen(int a, int b) {

	lastCompletion.reset();
	return clearScreenAndBuffer(a, b);

}

/**
 * @brief TAB-completion handler that extends @c editorComplete with directory
 * slash handling, completion-list state management, and screen repaint.
 *
 * Delegates to @c editorCompleteInternal('?') on double-TAB (list matches)
 * or @c editorCompleteInternal('!') on single TAB (insert/complete). At the start
 * of each attempt it clears the completion repaint snapshot and restores the
 * default Esc binding. After completion, if the input changed and the result is
 * a directory, it appends a trailing slash.
 *
 * It then repaints via @c clearScreenAndBuffer (which uses the Settings
 * Editor's repaint hook when one is installed, and clears the scroll buffer
 * otherwise) in two cases: when the input changed, or when a previously
 * displayed listing needs dismissing because this attempt did not display a new
 * one, even if the input is unchanged. The repaint also resets the page counter
 * and cached common prefix.
 *
 * When a completion list is displayed, Esc is rebound to
 * @c dismissCompletionListAndClearScreen (see @c installCompletionEscapeBinding): the first Esc
 * clears/repaints the list and restores the default binding, and a second Esc
 * exits. This applies to every prompt using this handler, including the
 * Settings Editor value prompt. If a repaint follows a displayed list (e.g. a
 * common prefix was inserted), the hijack is re-installed afterwards.
 *
 * @note When @c RetainAndRestoreLineEditorBuffer::g_editorCompletionMode is 1, the
 *       repaint path (@c clearScreenAndBuffer) stashes the current input in
 *       @c g_editorPendingText, clears the buffer and sets @c editorDone so the next
 *       loop iteration can restore the text. This function does not handle that
 *       mode itself.
 *
 * @param ignore       Numeric argument (unused).
 * @param invoking_key Triggering key (unused).
 * @return Return value of @c editorCompleteInternal.
 */
int completePrompt(int ignore, int invoking_key)
{

	(void)ignore;
	(void)invoking_key;

	const bool had_previous_listing = lastCompletion.has_value();

	// Start a fresh completion attempt.
	list_shown_during_completion = false;
	lastCompletion.reset();
	restoreDefaultEscapeBinding();

	editorCompletionAppendCharacter = '\0';

	const int old_point = editorCursor;
	const std::string old_text = editorCopyText(0, editorBufferEnd);

	int ret;
	if (editorLastCommand == completePrompt)
		ret = editorCompleteInternal('?');
	else
		ret = editorCompleteInternal('!');

	const std::string new_text = editorCopyText(0, editorBufferEnd);

	const bool input_changed =
		editorCursor != old_point || old_text != new_text;

	// Redraw when completion changes the input, or when a previous
	// listing was dismissed by an attempt that produced no new listing.
	if (input_changed ||
		(had_previous_listing && !list_shown_during_completion)) {

		if (input_changed) {
			posix::Stat st;
			if (posix::stat(new_text.c_str(), &st) == 0 && posix::isDirectory(st.st_mode)) {
				const std::size_t len = new_text.size();
				if (len > 0 && new_text[len - 1] != '/') {
					editorCursor = static_cast<int>(len);
					editorInsertText("/");
				}
			}
		}

		clearScreenAndBuffer(0, 0);

		// The redraw restores the default Esc binding. Reinstate the
		// completion-list binding only if this attempt displayed a list.
		if (list_shown_during_completion)
			installCompletionEscapeBinding();
	}

	list_shown_during_completion = false;

	return ret;

}

/**
 * @brief Restores line editor key bindings and re-inserts any pending buffer text.
 *
 * Rebinds line editor keys and, if a pending input line was saved in
 * RetainAndRestoreLineEditorBuffer::g_editorPendingText, installs a startup hook
 * that re-inserts it into the line editor buffer before the next prompt is
 * displayed. If no pending text exists, the startup hook is cleared.
 *
 * Key bindings set:
 * - `Ctrl+L` (`\f`): Clears/repaints the screen via @p clearScreenAndBuffer.
 *   The input buffer is only cleared (and stashed for restoration) when
 *   @c g_editorCompletionMode is active.
 * - `Tab`    (`\t`): Invokes custom completion via @p completePrompt.
 *
 * @note The startup hook consumes @p g_editorPendingText exactly once,
 *       clearing it after insertion to prevent repeated re-insertion.
 *
 * @see RetainAndRestoreLineEditorBuffer::g_editorPendingText
 * @see clearScreenAndBuffer()
 * @see completePrompt()
 */
void restoreLineEditorBuffer() {

	editorBindKey('\f', clearScreenAndBuffer);
	editorBindKey('\t', completePrompt);

	if (!RetainAndRestoreLineEditorBuffer::g_editorPendingText.empty()) {
		editorStartupHook = []() -> int {

			if (!RetainAndRestoreLineEditorBuffer::g_editorPendingText.empty()) {
				editorInsertText(RetainAndRestoreLineEditorBuffer::g_editorPendingText);
				editorCursor = editorBufferEnd;
				RetainAndRestoreLineEditorBuffer::g_editorPendingText = "";
			}
			return 0;

		};
	} else {
		editorStartupHook = nullptr;
	}

}

/**
 * @brief Arms a one-shot line editor startup hook that restores stashed input.
 *
 * If @c RetainAndRestoreLineEditorBuffer::g_editorPendingText is non-empty,
 * installs an @c editorStartupHook that re-inserts it into the buffer before
 * the next prompt is displayed, places the cursor at the end of the text,
 * then clears both the stash and the hook so the text is restored exactly once.
 * If the stash is empty, the function does nothing.
 *
 * Call immediately before @c editLine(). Unlike @c restoreLineEditorBuffer(),
 * it does not rebind any keys, so prompts that disable Tab completion and
 * Ctrl+L keep that behavior.
 *
 * @note The stash is filled by @c pgup_handler and @c pgdn_handler, and is
 *       cleared by @c LineEditorKeybindingGuard on scope exit.
 *
 * @see RetainAndRestoreLineEditorBuffer::g_editorPendingText
 * @see restoreLineEditorBuffer()
 */
void armPendingInputRestore() {

	if (RetainAndRestoreLineEditorBuffer::g_editorPendingText.empty()) return;
	editorStartupHook = []() -> int {

		editorInsertText(RetainAndRestoreLineEditorBuffer::g_editorPendingText);
		editorCursor = editorBufferEnd;
		RetainAndRestoreLineEditorBuffer::g_editorPendingText.clear();
		editorStartupHook = nullptr;   // one-shot
		return 0;

	};

}
