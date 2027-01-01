// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file themes.cppm
 * @brief Terminal UI theme management system for ISO Commander.
 */

export module isocmd.frontend.util.display.themes;

import std;

export {
	namespace UI {
		namespace Palette {
			inline constexpr std::string_view Reset    = "\033[0m";
			inline constexpr std::string_view Dim      = "\033[0;38;2;110;110;110m";
			inline constexpr std::string_view DimGray  = "\033[1;38;2;110;110;110m";
			inline constexpr std::string_view Red      = "\033[1;38;2;235;40;40m";
			inline constexpr std::string_view Green    = "\033[1;38;2;88;195;45m";
			inline constexpr std::string_view Yellow   = "\033[1;38;2;212;184;0m";
			inline constexpr std::string_view Blue     = "\033[1;38;2;0;115;215m";
			inline constexpr std::string_view Magenta  = "\033[1;38;2;235;50;245m";
			inline constexpr std::string_view Cyan     = "\033[1;38;2;92;194;200m";
			inline constexpr std::string_view DarkCyan = "\033[1;38;2;0;160;160m";
			inline constexpr std::string_view Black    = "\033[1;38;2;62;62;68m";
			inline constexpr std::string_view Orange   = "\033[1;38;2;235;120;20m";
			inline constexpr std::string_view Purple   = "\033[1;38;2;170;130;230m";
			inline constexpr std::string_view Brown    = "\033[1;38;2;150;70;20m";
			inline constexpr std::string_view Amber    = "\033[1;38;2;232;166;64m";
			inline constexpr std::string_view Rose     = "\033[1;38;2;232;118;170m";
			inline constexpr std::string_view White    = "\033[1;38;2;205;213;237m";
			inline constexpr std::string_view Gray     = "\033[1;38;2;140;140;148m";
			inline constexpr std::string_view BGNavy   = "\033[1;37;48;2;20;20;150m";
			inline constexpr std::string_view idxGreen    = "\033[1;38;2;120;220;160m";

			inline constexpr std::string_view PromptYellow = "\001\033[1;38;2;212;184;0m\002";
			inline constexpr std::string_view PromptIndexGreen = "\001\033[1;38;2;120;220;160m\002";

			/**
			 * Dynamic Colors
			 */
			extern std::string defaultColor;
			extern std::string BoldReset;
			extern std::string PromptBoldAlt;

			/**
			 * @brief Updates BoldReset and PromptBoldAlt based on the current 'defaultColor' string.
			 */
			void updateDefaultColors();
		} // namespace Palette

		/**
		 * @brief Shared roles for named themes. Original uses per-screen colors.
		 *
		 * Primary and secondary also indicate success and failure. Accent marks
		 * actions and files, muted styles labels and directories, and highlight
		 * emphasizes values. Lists use background for badges and alternateIndex
		 * for alternating rows. Warning also marks counts and device indices.
		 */
		struct MainTheme {
			std::string_view primary, secondary, accent;
			std::string_view muted, highlight, background;
			std::string_view warning, alternateIndex;
		};

		/**
		 * @brief Resolved terminal styles shared by all synchronous renderers.
		 * Views borrow the current base color. Refresh after changing appearance.
		 */
		struct Theme {
			std::string_view success, failure, warning, label, reset;
			std::string_view action, accent, prompt, heading, data;
			std::string_view file, image, missing, imported, command;
			std::string_view page, mount, index, alternateIndex, bracketBg;
			std::string_view databaseLabel, databasePath, stringCache;
			std::string_view completionHint, completionAction, size;
		};

		/** @brief Owned snapshot for USB screens that can outlive their caller. */
		struct WriteTheme {
			std::string success, failure, warning, label, reset;
			std::string file, size, editorPrompt, editorError, editorReset;
		};
	} // namespace UI

	using MainTheme = UI::MainTheme;
	using WriteTheme = UI::WriteTheme;

	/**
	 * GLOBAL STATE
	 */

	inline std::string_view skin = "white";
	extern std::string globalTheme;
	inline std::string_view color;

	/**
	 * @brief Resolves the configured skin and updates the active skin color.
	 */
	std::string_view updateSkinColor();

	/**
	 * FUNCTION DECLARATIONS
	 */

	/**
	 * @brief Returns the fixed IDX operation color, independent of the active theme.
	 */
	std::string_view getOperationColor(std::string_view operation);

	/** @brief Resolve screen roles from the active palette and base color. */
	UI::Theme getTheme();

	/** @brief Copy the styles needed by the USB writer. */
	WriteTheme getWriteTheme();

	/** @brief Mark one ANSI sequence as zero-width for the line editor. */
	std::string promptColor(std::string_view code);

	/**
	 * @brief Resolves the current theme structure based on the globalTheme string.
	 */
	const UI::MainTheme* getActiveTheme();
}
