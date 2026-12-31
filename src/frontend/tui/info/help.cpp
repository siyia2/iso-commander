// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file help.cpp
 * @brief Themed help screens and keyboard shortcut descriptions.
 */

module isocmd.frontend.tui.info.help;

import std;

import isocmd.frontend.util.terminal.control;
import isocmd.frontend.util.prompts.pause;
import isocmd.frontend.util.terminal.syncOutput;
import isocmd.frontend.util.display.themes;

namespace {
	/**
	 * @brief Theme color roles used to pick a fallback color from MainTheme.
	 *
	 * Backed by std::uint8_t and used only internally by resolveColor() and
	 * ThemeColors. The set of enumerators is exhaustive for the switch in
	 * resolveColor(); adding a new role requires adding a matching case there.
	 */
	enum class ColorRole : std::uint8_t {
		Accent,
		Highlight,
		Primary,
		Muted,
	};

	/**
	 * @brief Resolves a color for the current theme.
	 *
	 * When @p isOriginal is true (or @p theme is null), @p originalColor is
	 * returned as-is. Otherwise the themed color matching @p role is returned
	 * (theme->accent/highlight/primary/muted). Marked noexcept and
	 * [[nodiscard]]; the trailing `return originalColor;` after the switch is
	 * a defensive fallback that is unreachable for the current ColorRole set.
	 */
	[[nodiscard]] inline std::string_view resolveColor(
	    const MainTheme* theme,
	    bool isOriginal,
	    std::string_view originalColor,
	    ColorRole role) noexcept {
		if (isOriginal || theme == nullptr) {
			return originalColor;
		}

		switch (role) {
			case ColorRole::Accent:    return theme->accent;
			case ColorRole::Highlight: return theme->highlight;
			case ColorRole::Primary:   return theme->primary;
			case ColorRole::Muted:     return theme->muted;
		}
		return originalColor; // unreachable
	}

	/**
	 * @brief Aggregates resolved theme colors used by all help screens.
	 *
	 * The default constructor reads the current active theme and the
	 * "original" flag from globals (getActiveTheme(), globalTheme) at
	 * construction time. All members are lightweight std::string_view handles
	 * into either the global palette or the active theme, so no allocation
	 * occurs.
	 *
	 * Note: help functions construct a fresh ThemeColors inside their render
	 * lambda on every replay (including resize redraws), so theme changes made
	 * while the help screen is displayed are reflected on the next repaint.
	 * The "construct once per help screen" intuition is therefore wrong — one
	 * instance is constructed per draw.
	 */
	struct ThemeColors {
		const MainTheme* theme;
		bool isOriginal;

		std::string_view title;
		std::string_view head;
		std::string_view keysYellow;
		std::string_view keysBlue;
		std::string_view keysPurple;

		/**
		 * @brief Capture the active help palette for this repaint.
		 */
		ThemeColors() noexcept
		    : theme(getActiveTheme()),
		      isOriginal(globalTheme == "original"),
		      title     (resolveColor(theme, isOriginal, UI::Palette::Cyan,   ColorRole::Accent)),
		      head      (resolveColor(theme, isOriginal, UI::Palette::Green,  ColorRole::Accent)),
		      keysYellow(resolveColor(theme, isOriginal, UI::Palette::Yellow, ColorRole::Highlight)),
		      keysBlue  (resolveColor(theme, isOriginal, UI::Palette::Blue,   ColorRole::Primary)),
		      keysPurple(resolveColor(theme, isOriginal, UI::Palette::Purple, ColorRole::Muted)) {}
	};

	/** @brief Print a section from non-owning text fragments, preserving its final flush. */
	void printSection(const ThemeColors& tc, std::string_view head,
	                  std::initializer_list<std::string_view> body) {
		std::cout << tc.head << head << UI::Palette::BoldReset << "\n";
		for (auto part : body) {
			if (!part.empty()) {
				std::cout << part;
			}
		}
		std::cout << std::endl;
	}

	void printSection(const ThemeColors& tc, std::string_view head, std::string_view body) {
		printSection(tc, head, {body});
	}

	struct HotkeyOptions {
		bool leadingReset = false;
		bool resetBeforeMiddle = false;
		bool showCancelSearch = false;
		bool showClearScreen = false;
	};

	/** @brief Render the common hotkey rows, retaining each screen's reset sequences. */
	void printHotkeys(const ThemeColors& tc, HotkeyOptions options) {
		const std::string_view reset = UI::Palette::BoldReset;
		printSection(tc, "\n1. Hotkeys:", {
		    options.leadingReset ? std::string_view(reset) : std::string_view{},
		    "   • Exit             : ", tc.keysYellow, "Esc\n", reset,
		    "   • Quick Return     : ", tc.keysYellow, "Ctrl+d\n", reset,
		    options.showCancelSearch ? std::string_view(reset) : std::string_view{},
		    options.showCancelSearch ? "   • Cancel Search    : " : "", options.showCancelSearch ? tc.keysYellow : std::string_view{},
		    options.showCancelSearch ? "Ctrl+c\n" : "",
		    options.resetBeforeMiddle ? std::string_view(reset) : std::string_view{},
		    "   • Go to Middle     : ", tc.keysYellow, "Ctrl+g\n", reset,
		    "   • Erase Left/Right : ", tc.keysYellow, "Ctrl+u/k",
		    options.showClearScreen ? "\n" : "", options.showClearScreen ? std::string_view(reset) : std::string_view{},
		    options.showClearScreen ? "   • Clear Screen     : " : "", options.showClearScreen ? tc.keysYellow : std::string_view{},
		    options.showClearScreen ? "Ctrl+l" : ""});
	}

	/** @brief Render selection-specific shortcuts, including optional rows. */
	void printSelectionKeys(const ThemeColors& tc, bool isUnmount, bool isAtISOListForHelp) {
		const auto reset = UI::Palette::BoldReset;
		const auto blue = tc.keysBlue;
		std::cout << tc.head << "\n3. Special Keys:" << reset << "\n";
		const auto row = [&](std::string_view key, std::string_view description) {
			std::cout << "   " << reset << "• " << blue << key << reset << description;
		};
		row("'~'", "                : View Full/Compact\n");
		if (!isUnmount) {
			row("'*'", "                : View FilenamesOnly\n");
		}
		row("'/'", "                : Filter (! = NOT, ; = OR, & = AND)\n");
		if (isAtISOListForHelp) {
			row("'R'", "                : Refresh ISOs from FolderPath history\n");
		}
		row("'P'|'C' ", "           : Process|Clear pending indices\n");
		row("'PgDn'|'PgUp'|'g#' ", ": Pagination Next|Previous|GoTo page");
		std::cout << std::endl;
	}
} // namespace

/** @brief Public help functions. */

/**
 * @brief Displays an interactive help guide detailing how to select and
 * filter items within lists.
 *
 * The body is wrapped in a `render` lambda so a resize while waiting at the
 * "↵ to return..." prompt redraws the help text (not just the prompt). The
 * lambda captures all three parameters by reference; they are live references
 * the caller may update between invocations, so each replay must observe the
 * current values. A fresh ThemeColors is constructed on every replay, so a
 * theme change while the screen is open is reflected on the next redraw.
 *
 * Content adjustments:
 *   • @p isUnmount switches the section-2 heading from "Selecting Files" to
 *     "Selecting Mount-Points" and suppresses the '*' (FilenamesOnly) line in
 *     section 3.
 *   • (@p isUnmount || @p isMount) appends "/All" to the "Pending" label in
 *     section 2 and adds the "'00'" alternative to the pending-indices entry.
 *   • @p isAtISOListForHelp includes the 'R' (Refresh ISO list from
 *     FolderPath history) line in section 3.
 *
 * Sections rendered are numbered 1, 2, 3, 4.
 *
 * @param isAtISOListForHelp Live reference; when true, the ISO-list-only
 *                           'R' refresh entry is included.
 * @param isUnmount          Live reference; true when the help is shown from
 *                           an unmount flow (changes heading and hides '*').
 * @param isMount            Live reference; true when the help is shown from
 *                           a mount flow (contributes to the "Pending/All"
 *                           label and '00' alternative).
 */
void helpSelections(bool& isAtISOListForHelp, const bool& isUnmount, const bool& isMount) {
	auto render = [&] {
		const ThemeColors tc;
		SyncOutput sync;
		clearScrollBuffer();

		printHotkeys(tc, {.leadingReset = true});

		printSection(tc, isUnmount ? "\n2. Selecting Mount-Points (↵):" : "\n2. Selecting Files (↵):", {
		    UI::Palette::BoldReset, "   • Single/Multiple : ", tc.keysPurple, "'1' or '1 5 6'\n",
		    UI::Palette::BoldReset, "   • Range/Combine   : ", tc.keysPurple, "'1-3' or '1-3 5 7-9'\n",
		    UI::Palette::BoldReset, "   • Pending", (isUnmount || isMount) ? "/All" : "    ",
		    "     : ", tc.keysPurple, "'1-3 5;'", (isUnmount || isMount) ? " or '00'" : ""});
		printSelectionKeys(tc, isUnmount, isAtISOListForHelp);
		printSection(tc, "\n4. Tips:",
		    "   • Indices^ always refer to the source list\n"
		    "   • Filtering is unconstrained by pagination");
	};

	pressEnterToReturnWithRepaint(render);
}

/**
 * @brief Displays a help guide for the settings editor.
 *
 * Renders three numbered sections ("1. Hotkeys", "2. Selecting Categories/Edits",
 * "3. Tips") via a `render` lambda. The lambda is replayed by the resize
 * watcher and the press-Enter prompt, with a fresh ThemeColors constructed
 * on each replay so theme changes are picked up on the next redraw.
 *
 * Colors: hotkey values use `keysYellow`, selection examples use `keysPurple`.
 *
 * Blocks until the user presses Enter, then returns.
 */
void helpSettingsEditor(bool insideCategories) {
	auto render = [&] {
		const ThemeColors tc;
		SyncOutput sync;
		clearScrollBuffer();

		printHotkeys(tc, {.leadingReset = true});
		printSection(tc, insideCategories ? "\n2. Selecting Settings (↵):"
		                                 : "\n2. Selecting Categories (↵):", {
		    UI::Palette::BoldReset, "   • Single/Multiple : ", tc.keysPurple, "'1' or '1 5 6'\n",
		    UI::Palette::BoldReset, "   • Range/Combine   : ", tc.keysPurple, "'1-3' or '1-3 5 7-9'",
		    UI::Palette::BoldReset});
		printSection(tc, "\n3. Tips:",
		    {insideCategories
		        ? "   • Select multiple settings to edit them in sequence\n"
		        : "   • Select multiple categories to display their settings together\n",
		    "   • Changes auto-save; memory fallback if config is unavailable"});
	};

	pressEnterToReturnWithRepaint(render);
}

/**
 * @brief Displays a help guide for directory-related prompts (Copy/Move and
 * ISO import/convert flows).
 *
 * The content adapts to @p isCpMv (copy/move vs import/convert), to
 * @p ImportISO (ISO import vs image-cache convert), and, for copy/move, to
 * @p isCopy (tips and overwrite guidance differ between cp and mv). Uses the
 * same `render` lambda + pressEnterToReturnWithRepaint pattern as the other
 * help screens; a fresh ThemeColors is constructed per replay.
 *
 * Content adjustments:
 *   • When @p isCpMv is false, an extra "Cancel Search : Ctrl+c" hotkey line
 *     is inserted, and a Cleanup/Display Commands section is shown instead of
 *     the copy/move tips. In that section, the '!clr' description is
 *     "Clear IsoDatabase" when @p ImportISO is true and "Clear corresponding
 *     ImageCache" otherwise; the display line is "'ls'|'*stats'" when
 *     @p ImportISO is false and "'*stats'" only when it is true.
 *   • When @p isCpMv is true, an Overwrite line is added to section 2, and
 *     the tips section differs between cp and mv (self-copy vs same-device /
 *     multi-destination behavior); @p isCopy selects between them.
 *
 * Rendered section numbering is contiguous in both branches (1,2,3 for
 * copy/move; 1,2,3,4 for import/convert).
 *
 * @param isCpMv     True for copy/move flows; false for import/convert.
 * @param ImportISO True when the flow imports ISOs into the database.
 * @param isCopy     True for copy (cp); ignored unless @p isCpMv is true.
 */
void helpSearches(bool isCpMv, bool ImportISO, bool isCopy) {
	auto render = [&] {
		const ThemeColors tc;
		SyncOutput sync;
		clearScrollBuffer();

		printHotkeys(tc, {
		    .resetBeforeMiddle = true,
		    .showCancelSearch = !isCpMv,
		    .showClearScreen = true
		});

		printSection(tc, "\n2. Selecting FolderPaths (↵):", {
		    "   • Single/Multiple : '/dir/' or '/dir1/;/dir2/'\n",
		    isCpMv ? "   • Overwrite       : Append -o (e.g., '/dir/ -o')\n"
		             "   • Missing         : Created automatically" : ""});

		if (isCpMv) {
			printSection(tc, "\n3. Tips:",
			        isCopy
			            ? "   • Cannot copy a source file to itself\n"
			              "   • Filename conflicts are queued sequentially"
			            : "   • Same-device renames are instant\n"
			              "   • Filename conflicts are queued sequentially");
		} else {
			const auto reset = UI::Palette::BoldReset;
			printSection(tc, "3. Cleanup/Display Commands (↵):", {
			    "   ", reset, "• ", tc.keysYellow, "'!clr'       ", reset,
			    ImportISO ? " : Clear IsoDatabase\n" : " : Clear corresponding ImageCache\n",
			    "   ", reset, "• ", tc.keysYellow, "'!clr_paths' ", reset, " : Clear FolderPath history\n",
			    "   ", reset, "• ", tc.keysYellow, "'!clr_filter'", reset, " : Clear FilterTerm history\n",
			    "   ", reset, "• ", tc.keysBlue, ImportISO ? "'*stats'     " : "'ls'|'*stats'", reset,
			    ImportISO ? " : Display stats" : " : Display entries|stats"});
			printSection(tc, "\n4. Tips:", {
			    "   • ", reset, "Tab completion supports ! and * command prefixes\n",
			    "   • ", reset, "Invalid paths => non-existent FolderPaths"});
		}
	};

	pressEnterToReturnWithRepaint(render);
}

/**
 * @brief Displays a help guide for ISO-to-Device mappings (write2usb).
 *
 * Renders sections "Hotkeys", "Selecting Pairs", and "Tips" via a `render`
 * lambda replayed by the resize watcher and the press-Enter prompt, with a
 * fresh ThemeColors constructed per replay. Takes no parameters; the layout
 * is fixed. Section numbering is contiguous (1, 2, 3).
 */
void helpMappings() {
	auto render = [&] {
		const ThemeColors tc;
		SyncOutput sync;
		clearScrollBuffer();

		printHotkeys(tc, {.showClearScreen = true});

		printSection(tc, "\n2. Selecting Pairs (↵):",
		    "   • Syntax   : Index>Device (e.g., '1>/dev/sdc')\n"
		    "   • Multiple : Separate with ';' (e.g., '1>/dev/sdc;2>/dev/sdd')");

		printSection(tc, "\n3. Tips:",
		    "   • Tab-complete INDEX>DEVICE pairs for faster assignment\n"
		    "   • Only unmounted parent devices are eligible for write2usb");
	};

	pressEnterToReturnWithRepaint(render);
}
