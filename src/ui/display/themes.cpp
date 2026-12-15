// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file themes.cpp
 * @brief Terminal color palettes and theme selection.
 */

// Defines terminal color palettes and resolves theme-specific UI rendering colors.

module isocmd.ui.display.themes;

import std;


namespace UI::Palette {
	/**
	 * @brief Configured base foreground color name.
	 */
	std::string defaultColor = "white";

	/**
	 * @brief Bold foreground sequence used to restore the configured base color.
	 */
	std::string BoldReset = "\033[1;38;2;205;213;237m";

	/**
	 * @brief Default bold foreground sequence with non-printing prompt markers.
	 */
	std::string PromptBoldAlt = "\001\033[1;38;2;205;213;237m\002";
}

/**
 * @brief Name of the selected main theme.
 */
std::string globalTheme = "original";

namespace {
	// --- THEME DEFINITIONS ---

	// Dummy holder for originalTheme, since the original theme uses a complex combination from original colors
	constexpr UI::MainTheme OriginalTheme  = {"","","","","","","",""};
	// primary, secondary, accent, muted, highlight, background, warning, indexDouble
	constexpr UI::MainTheme ClassicTheme    =  {  "\033[1;38;2;229;169;61m",  "\033[1;38;2;224;108;117m", "\033[1;38;2;198;120;221m", "\033[1;38;2;140;140;148m", "\033[1;38;2;240;220;120m", "\033[48;2;32;30;28m",   "\033[1;38;2;255;152;72m",  "\033[1;38;2;86;182;194m"  };
	constexpr UI::MainTheme HighContrast    =  {  "\033[1;38;2;255;255;255m", "\033[1;38;2;255;238;88m",  "\033[1;38;2;90;230;240m",  "\033[1;38;2;190;190;190m", "\033[1;38;2;105;240;120m", "\033[48;2;12;12;12m",   "\033[1;38;2;255;160;70m",  "\033[1;38;2;120;150;255m" };
	constexpr UI::MainTheme NeonTheme       =  {  "\033[1;38;2;255;95;190m",  "\033[1;38;2;60;190;255m",  "\033[1;38;2;140;255;80m",  "\033[1;38;2;130;130;150m", "\033[1;38;2;255;235;80m",  "\033[48;2;22;18;34m",   "\033[1;38;2;255;170;60m",  "\033[1;38;2;170;120;255m" };
	constexpr UI::MainTheme OceanTheme      =  {  "\033[1;38;2;90;165;245m",  "\033[1;38;2;80;205;215m",  "\033[1;38;2;130;225;190m", "\033[1;38;2;110;140;175m", "\033[1;38;2;160;225;245m", "\033[48;2;16;30;46m",   "\033[1;38;2;255;205;90m",  "\033[1;38;2;255;130;90m"  };
	constexpr UI::MainTheme SunsetTheme     =  {  "\033[1;38;2;245;150;70m",  "\033[1;38;2;232;92;92m",   "\033[1;38;2;222;115;165m", "\033[1;38;2;178;128;102m", "\033[1;38;2;255;196;170m", "\033[48;2;38;22;22m",   "\033[1;38;2;255;226;100m", "\033[1;38;2;80;190;200m"  };
	constexpr UI::MainTheme ForestTheme     =  {  "\033[1;38;2;125;190;95m",  "\033[1;38;2;90;185;160m",  "\033[1;38;2;190;230;120m", "\033[1;38;2;130;150;100m", "\033[1;38;2;240;225;140m", "\033[48;2;18;30;20m",   "\033[1;38;2;235;170;70m",  "\033[1;38;2;170;135;235m" };
	constexpr UI::MainTheme MidnightTheme   =  {  "\033[1;38;2;190;120;255m", "\033[1;38;2;130;140;255m", "\033[1;38;2;240;140;220m", "\033[1;38;2;125;125;190m", "\033[1;38;2;220;205;255m", "\033[48;2;24;20;42m",   "\033[1;38;2;255;175;110m", "\033[1;38;2;110;200;150m" };
	constexpr UI::MainTheme MonoTheme       =  {  "\033[1;38;2;255;255;255m", "\033[1;38;2;180;180;180m", "\033[1;38;2;200;205;210m", "\033[1;38;2;90;90;90m",    "\033[1;38;2;210;210;210m", "\033[48;2;40;40;40m",   "\033[1;38;2;170;170;170m", "\033[1;38;2;130;130;130m" };
	constexpr UI::MainTheme RetroTheme      =  {  "\033[1;38;2;240;178;60m",  "\033[1;38;2;214;120;60m",  "\033[1;38;2;190;185;100m", "\033[1;38;2;140;115;85m",  "\033[1;38;2;255;214;120m", "\033[48;2;34;24;14m",   "\033[1;38;2;240;100;60m",  "\033[1;38;2;90;160;230m"  };
	constexpr UI::MainTheme CrimsonTheme    =  {  "\033[1;38;2;232;84;84m",   "\033[1;38;2;240;140;110m", "\033[1;38;2;230;120;170m", "\033[1;38;2;165;120;120m", "\033[1;38;2;255;205;200m", "\033[48;2;34;14;16m",   "\033[1;38;2;255;185;70m",  "\033[1;38;2;70;190;190m"  };
	constexpr UI::MainTheme DraculaTheme    =  {  "\033[1;38;2;189;147;249m", "\033[1;38;2;255;121;198m", "\033[1;38;2;96;233;130m",  "\033[1;38;2;110;128;185m", "\033[1;38;2;241;250;140m", "\033[48;2;28;30;40m",   "\033[1;38;2;255;184;108m", "\033[1;38;2;0;134;57m"    };
	constexpr UI::MainTheme TokyoNightTheme =  {  "\033[1;38;2;135;175;255m", "\033[1;38;2;224;82;151m",  "\033[1;38;2;158;206;106m", "\033[1;38;2;115;127;183m", "\033[1;38;2;224;175;104m", "\033[48;2;26;27;38m",   "\033[1;38;2;255;158;100m", "\033[1;38;2;31;173;104m"  };
	constexpr UI::MainTheme PaperTheme      =  {  "\033[1;38;2;203;191;164m", "\033[1;38;2;230;110;95m",  "\033[1;38;2;180;145;225m", "\033[1;38;2;150;140;120m", "\033[1;38;2;130;200;120m", "\033[48;2;35;28;18m",   "\033[1;38;2;235;160;70m",  "\033[1;38;2;90;200;210m"  };
	constexpr UI::MainTheme SakuraTheme     =  {  "\033[1;38;2;240;150;190m", "\033[1;38;2;235;120;105m", "\033[1;38;2;160;145;235m", "\033[1;38;2;160;140;152m", "\033[1;38;2;110;200;150m", "\033[48;2;30;20;35m",   "\033[1;38;2;235;165;70m",  "\033[1;38;2;90;200;220m"  };

	/**
	 * @brief Look up a sorted palette entry by name and return the fallback for an unknown name.
	 */
	template <class T, std::size_t N>
	T lookup(const std::pair<std::string_view, T> (&table)[N], std::string_view name,
		std::type_identity_t<T> fallback) {

		const auto it = std::ranges::lower_bound(table, name, {}, &std::pair<std::string_view, T>::first);
		return it != std::end(table) && it->first == name ? it->second : fallback;

	}
} // namespace

/**
 * @brief Updates the default bold foreground color and its prompt representation.
 *
 * Resolves the configured base color using a sorted lookup table, falling back
 * to white for an unrecognized name. The prompt variant encloses the ANSI
 * sequence in non-printing markers for the native line editor.
 */
void UI::Palette::updateDefaultColors() {

	using namespace UI::Palette;

	static constexpr std::pair<std::string_view, std::string_view> colorMap[] = {
		{"ash",      "\033[1;38;2;172;192;174m"},
		{"black",    "\033[1;38;2;62;62;68m"},
		{"charcoal", "\033[1;38;2;80;94;108m"},
		{"gray",     "\033[1;38;2;146;146;152m"},
		{"silver",   "\033[1;38;2;192;192;192m"},
		{"steel",    "\033[1;38;2;106;128;154m"},
		{"white",    "\033[1;38;2;205;213;237m"}
	};

	BoldReset = lookup(colorMap, defaultColor, "\033[1;38;2;205;213;237m");
	PromptBoldAlt = "\001" + BoldReset + "\002";
}

/**
 * @brief Resolves the configured skin and updates the active skin color.
 *
 * @return ANSI color sequence for the selected skin, or Reset if unrecognized.
 */
std::string_view updateSkinColor() {

	using namespace UI::Palette;
	static constexpr std::pair<std::string_view, std::string_view> skinMap[] = {
		{"amber",    Amber},
		{"black",    Black},
		{"cyan",     Cyan},
		{"gray",     Gray},
		{"green",    Green},
		{"purple",   Purple},
		{"rose",     Rose},
		{"white",    White},
	};
	color = lookup(skinMap, skin, Reset);
	return color;

}

/**
 * @brief Looks up the configured main theme by name.
 *
 * @return Pointer to the matching static theme, or OriginalTheme if unrecognized.
 */
const UI::MainTheme* getActiveTheme() {

	static constexpr std::pair<std::string_view, const UI::MainTheme*> themeTable[] = {
		{"classic",       &ClassicTheme},
		{"crimson",       &CrimsonTheme},
		{"dracula",       &DraculaTheme},
		{"forest",        &ForestTheme},
		{"high_contrast", &HighContrast},
		{"midnight",      &MidnightTheme},
		{"mono",          &MonoTheme},
		{"neon",          &NeonTheme},
		{"ocean",         &OceanTheme},
		{"original",      &OriginalTheme},
		{"paper",         &PaperTheme},
		{"retro",         &RetroTheme},
		{"sakura",        &SakuraTheme},
		{"sunset",        &SunsetTheme},
		{"tokyo",         &TokyoNightTheme},
	};
	return lookup(themeTable, globalTheme, &OriginalTheme);
}

// ============================================================
//  Interactive Prompts & Input
// ============================================================

/**
 * @brief Selects a fixed operation label color independently of the active theme.
 *
 * @param operation Operation name or supported alias.
 * @return ANSI color sequence, or the default bold color for an unmatched name.
 */
std::string_view getOperationColor(std::string_view operation) {

	using namespace UI::Palette;

	static constexpr std::pair<std::string_view, std::string_view> colors[] = {
		{"mount", Green}, {"cp", Green}, {"umount", Yellow}, {"mv", Yellow},
		{"write2usb", Yellow}, {"w2usb", Yellow}, {"rm", Red}, {"c2iso", Orange},
		{"ccd2iso", Orange}, {"mdf2iso", Orange}, {"nrg2iso", Orange},
		{"daa2iso", Orange}, {"uif2iso", Orange}, {"b5i2iso", Orange},
		{"cdi2iso", Orange}, {"pdi2iso", Orange}
	};
	const auto it = std::ranges::find(colors, operation, &std::pair<std::string_view, std::string_view>::first);
	return it != std::end(colors) ? it->second : std::string_view{BoldReset};

}

/**
 * @brief Mark an escape sequence as nonprinting for the line editor.
 */
static std::string promptColor(std::string_view code) {

	return "\001" + std::string(code) + "\002";

}

/**
 * @brief Resolve the active colors for ordinary input prompts.
 */
LineEditorAndPromptTheme getPromptTheme() {

	using namespace UI::Palette;
	const auto primary = globalTheme == "original" ? Blue : getActiveTheme()->muted;
	return {promptColor(primary),   promptColor(Cyan),  promptColor(Orange),
		promptColor(BoldReset), promptColor(Green), promptColor(Green)};

}

/**
 * @brief Resolve the filter prompt colors for the selected operation.
 */
LineEditorAndPromptTheme getFilterTheme(const std::string& operationColor, bool includeIso) {

	using namespace UI::Palette;
	const auto& t = *getActiveTheme();
	const bool orig = globalTheme == "original";
	const auto highlight = operationColor.empty() ? t.highlight : std::string_view(operationColor);
	return {promptColor(orig ? Blue : t.muted),
		promptColor(Cyan),
		promptColor(orig ? Orange : highlight),
		promptColor(BoldReset),
		includeIso ? promptColor(orig ? Green : t.accent) : "",
		std::string(orig ? Brown : t.muted)};

}

/**
 * @brief Resolve colors for completion headings, files and directory entries.
 */
LineEditorColors resolveLineEditorTheme() {

	using namespace UI::Palette;
	const auto& t = *getActiveTheme();
	if (globalTheme == "original")
		return {Brown.data(), Yellow.data(), Blue.data(),  DimGray.data(),
			Reset.data(), Yellow.data(), Purple.data()};
	return {t.muted.data(), t.accent.data(),  t.accent.data(), DimGray.data(),
		Reset.data(),   t.warning.data(), t.accent.data()};

}

/**
 * @brief Resolves colors for image lists and navigation elements.
 *
 * @return List rendering colors derived from the active theme or original palette.
 */
PrintListTheme getListColors() {

	const MainTheme* theme = getActiveTheme();
	const bool isOriginal = (globalTheme == "original");
	return {
		isOriginal ? UI::Palette::DarkCyan  : theme->accent,
		isOriginal ? UI::Palette::Brown     : theme->muted,
		isOriginal ? UI::Palette::Yellow    : theme->warning,
		isOriginal ? UI::Palette::Magenta   : theme->accent,
		isOriginal ? UI::Palette::Orange    : theme->highlight,
		isOriginal ? UI::Palette::Blue      : theme->background,
		UI::Palette::DimGray,
		isOriginal ? UI::Palette::Red       : theme->secondary,
		isOriginal ? UI::Palette::Green     : theme->indexDouble,
		isOriginal ? UI::Palette::BoldReset : theme->muted,
		isOriginal ? UI::Palette::BGNavy    : theme->background,  // bracketBg
		isOriginal ? UI::Palette::Green     : theme->accent       // procText
	};

}

// ============================================================
//  File Operations
// ============================================================

/**
 * @brief Resolves colors for copy, move and delete operations.
 *
 * @return Color sequences for paths, status labels and interactive prompts.
 */
CpMvRmColors getCpMvRmColors() {

	const MainTheme* theme = getActiveTheme();
	const bool isOriginal = (globalTheme == "original");

	CpMvRmColors colors;
	colors.arrow         = UI::Palette::BoldReset;
	colors.dir           = isOriginal ? UI::Palette::BoldReset  : theme->muted;
	colors.iso           = isOriginal ? UI::Palette::Magenta    : theme->accent;
	colors.error_label   = isOriginal ? UI::Palette::Red        : theme->secondary;
	colors.error_path    = isOriginal ? UI::Palette::Yellow      : theme->warning;
	colors.success_label = isOriginal ? UI::Palette::BoldReset  : theme->muted;
	colors.success_path  = isOriginal ? UI::Palette::Green      : theme->primary;
	colors.dest_path     = isOriginal ? UI::Palette::Blue       : theme->accent;
	colors.abort         = isOriginal ? UI::Palette::Yellow      : theme->warning;
	colors.prompt_green  = isOriginal ? UI::Palette::Green      : theme->accent;
	colors.prompt_blue   = isOriginal ? UI::Palette::Blue       : theme->muted;

	return colors;

}

/**
 * @brief Resolves colors for image conversion results.
 *
 * @return Color sequences for error, missing, successful and skipped results.
 */
ConversionThemeStrings getConversionThemeStrings() {

	const MainTheme* theme = getActiveTheme();
	const bool isOriginal = (globalTheme == "original");

	return ConversionThemeStrings{
		.errLabel     = isOriginal ? UI::Palette::Red      : theme->secondary,
		.errPath      = isOriginal ? UI::Palette::Yellow   : theme->warning,
		.missingLabel = isOriginal ? UI::Palette::Purple   : theme->secondary,
		.okLabel      = isOriginal ? UI::Palette::BoldReset : theme->muted,
		.okPath       = isOriginal ? UI::Palette::Green    : theme->primary,
		.skipLabel    = isOriginal ? UI::Palette::Yellow   : theme->warning,
		.skipPath     = isOriginal ? UI::Palette::Green    : theme->primary
	};

}

/**
 * @brief Resolves colors for the USB writing interface.
 *
 * Includes device mapping, progress rows, status messages and editor prompts.
 * Editor color sequences are wrapped in non-printing markers.
 *
 * @return USB writing and prompt color configuration.
 */
WriteTheme getWriteTheme() {

	using namespace UI::Palette;
	const auto& t = *getActiveTheme();
	const bool orig = globalTheme == "original";
	WriteTheme w;
	w.errLabel = w.colorFailure = orig ? Red : t.secondary;
	w.errPath = w.warnLabel = w.indexCol = w.deviceCol = w.colorWarning = orig ? Yellow : t.warning;
	w.infoLabel = w.colorSuccess = orig ? Green : t.primary;
	w.bold = w.speedCol = BoldReset;
	w.headerCol = orig ? Green : t.accent;
	w.pathCol = w.colorStatus = orig ? BoldReset : t.muted;
	w.fileCol = orig ? Magenta : t.accent;
	w.sizeCol = orig ? Purple : t.highlight;
	w.warnCol = orig ? Red : t.warning;
	w.editorLabelCol = promptColor(w.headerCol);
	w.editorPrimaryCol = promptColor(orig ? Blue : t.muted);
	w.editorHighlightCol = promptColor(w.errPath);
	w.editorErrorCol = promptColor(w.errLabel);
	w.editorResetCol = promptColor(BoldReset);
	return w;
}

/**
 * @brief Build the active message palette for database or operation reports.
 */
static VerboseAndDatabaseTheme messageColors(bool database) {

	using namespace UI::Palette;
	const auto& t = *getActiveTheme();
	const bool orig = globalTheme == "original";
	VerboseAndDatabaseTheme colors;
	colors.red = orig ? Red : t.secondary;
	colors.yellow = orig ? Yellow : t.warning;
	colors.green = orig ? Green : (database ? t.accent : t.primary);
	colors.purple = orig ? Purple : t.secondary;
	if (!database)
		colors.magenta = orig ? Magenta : t.highlight;
	colors.blue = orig ? Blue : (database ? t.muted : t.primary);
	colors.orange = orig ? Orange : t.highlight;
	colors.bold = orig ? BoldReset : t.muted;
	colors.reset = BoldReset;
	return colors;

}

/**
 * @brief Return the colors used by database and search messages.
 */
VerboseAndDatabaseTheme getDatabaseTheme() { return messageColors(true); }

/**
 * @brief Return the colors used to display grouped operation results.
 */
VerboseAndDatabaseTheme getVerboseTheme() { return messageColors(false); }

/**
 * @brief Resolve the semantic colors used by the settings editor.
 */
SemanticUIColors resolveOptionsTheme() {

	using namespace UI::Palette;
	const auto& t = *getActiveTheme();
	if (globalTheme == "original")
		return {BoldReset, Blue, Yellow, Red, BoldReset, Blue, Green, BoldReset, Brown};
	return {t.muted, t.accent, t.warning, t.secondary, BoldReset, t.muted, t.accent, t.accent, t.muted};

}

/**
 * @brief Resolve the semantic colors used in database screens.
 */
SemanticUIColors resolveDatabaseTheme() {

	using namespace UI::Palette;
	auto colors = resolveOptionsTheme();
	if (globalTheme == "original")
		colors.label = Green;
	colors.path = globalTheme == "original" ? Orange : colors.warning;
	colors.str = Cyan;
	return colors;

}

/**
 * @brief Resolve status and path colors for verbose result lines.
 */
SemanticUIColors resolveVerboseTheme() {

	using namespace UI::Palette;
	const auto& t = *getActiveTheme();
	if (globalTheme == "original")
		return {BoldReset, {}, Yellow, Red, BoldReset, Green, Blue, {}, {}};
	return {t.muted, {}, t.warning, t.secondary, BoldReset, t.primary, t.accent, {}, {}};

}

/**
 * @brief Resolve the colors of progress bars and completion statuses.
 */
ProgressBarColors resolveProgressTheme() {

	using namespace UI::Palette;
	const auto& t = *getActiveTheme();
	if (globalTheme == "original")
		return {Green.data(), Red.data(), Yellow.data(), BoldReset.data(), BoldReset.data()};
	return {t.primary.data(), t.secondary.data(), t.warning.data(), t.muted.data(), BoldReset.data()};

}
