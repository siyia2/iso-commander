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

		/** @brief Base palette shared by screens using the active theme. */
		struct MainTheme { std::string_view primary, secondary, accent, muted, highlight, background, warning, indexDouble;
		};

		/** @brief Colors for list headings, row indices and path components. */
		struct PrintListTheme { std::string_view accent, head, num, iso, img, mnt, square, indexA, indexB, dir, bracketBg, procText;
		};

		/** @brief USB mapping, device status and writer prompt colors. */
		struct WriteTheme { std::string errLabel, errPath, warnLabel, infoLabel, bold, headerCol, indexCol, pathCol, fileCol, sizeCol, warnCol,
				colorSuccess, colorFailure, colorWarning, colorStatus, speedCol, deviceCol, editorLabelCol, editorPrimaryCol, editorHighlightCol, editorErrorCol, editorResetCol;
		};

		/** @brief Colors for copy, move and removal prompts and results. */
		struct CpMvRmColors { std::string_view arrow, dir, iso, error_label, error_path, success_label, success_path, dest_path, abort, prompt_green, prompt_blue;
		};

		/** @brief Display styles for conversion diagnostics. */
		struct ConversionThemeStrings { std::string_view errLabel, errPath, missingLabel, okLabel, okPath, skipLabel, skipPath;
		};

		/** @brief Styles shared by operation reports and database messages. */
		struct VerboseAndDatabaseTheme { std::string red, yellow, green, purple, magenta, blue, orange, bold, reset;
		};

		/** @brief Styles for ordinary and filter prompts. */
		struct LineEditorAndPromptTheme { std::string primary, filter, highlight, reset, iso, accent;
		};

		/** @brief Map message roles to colors for settings and result screens. */
		struct SemanticUIColors { std::string_view label, accent, warning, error, reset, path, highlight, data, str;
		};

		/** @brief Colors for completion headings and candidate types. */
		struct LineEditorColors {
			const char* label, *hint, *dir, *file, *reset;
			const char* warning, *accent;
		};

		/** @brief Colors for progress bars and task outcomes. */
		struct ProgressBarColors { const char* success, *failure, *warning, *status, *reset;
		};
	} // namespace UI

	using MainTheme      		  = UI::MainTheme;
	using PrintListTheme 		  = UI::PrintListTheme;
	using WriteTheme     		  = UI::WriteTheme;
	using VerboseAndDatabaseTheme = UI::VerboseAndDatabaseTheme;
	using LineEditorAndPromptTheme  = UI::LineEditorAndPromptTheme;
	using CpMvRmColors            = UI::CpMvRmColors;
	using ConversionThemeStrings  = UI::ConversionThemeStrings;
	using SemanticUIColors        = UI::SemanticUIColors;
	using LineEditorColors          = UI::LineEditorColors;
	using ProgressBarColors       = UI::ProgressBarColors;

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

	/**
	 * @brief Resolves colors for the USB writing interface.
	 */
	WriteTheme getWriteTheme();

	/**
	 * @brief Resolves colors for image lists and navigation elements.
	 */
	PrintListTheme getListColors();

	/**
	 * @brief Resolves colors for copy, move and delete operations.
	 */
	CpMvRmColors getCpMvRmColors();

	/**
	 * @brief Resolves colors for image conversion results.
	 */
	ConversionThemeStrings getConversionThemeStrings();

	/**
	 * @brief Resolve colors for completion headings, files and directory entries.
	 */
	LineEditorColors resolveLineEditorTheme();

	/**
	 * @brief Resolve the colors of progress bars and completion statuses.
	 */
	ProgressBarColors resolveProgressTheme();

	/**
	 * @brief Resolve the semantic colors used by the settings editor.
	 */
	SemanticUIColors resolveOptionsTheme();

	/**
	 * @brief Resolve status and path colors for verbose result lines.
	 */
	SemanticUIColors resolveVerboseTheme();

	/**
	 * @brief Resolve the semantic colors used in database screens.
	 */
	SemanticUIColors resolveDatabaseTheme();

	/**
	 * @brief Return the colors used to display grouped operation results.
	 */
	VerboseAndDatabaseTheme getVerboseTheme();

	/**
	 * @brief Return the colors used by database and search messages.
	 */
	VerboseAndDatabaseTheme getDatabaseTheme();

	/**
	 * @brief Resolve the active colors for ordinary input prompts.
	 */
	LineEditorAndPromptTheme getPromptTheme();

	/**
	 * @brief Resolve the filter prompt colors for the selected operation.
	 */
	LineEditorAndPromptTheme getFilterTheme(std::string_view operationColor, bool includeIso);

	/**
	 * @brief Resolves the current theme structure based on the globalTheme string.
	 */
	const UI::MainTheme* getActiveTheme();
}
