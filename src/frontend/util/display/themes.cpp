// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file themes.cpp
 * @brief Terminal color palettes and theme selection.
 */

module isocmd.frontend.util.display.themes;

import std;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.text.strings;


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
} // namespace UI::Palette

/**
 * @brief Name of the selected main theme.
 */
std::string globalTheme = "original";

namespace {
	/** @brief Empty strings keep the original and unknown-theme fallback null-terminated. */
	constexpr UI::MainTheme OriginalTheme{"", "", "", "", "", "", "", ""};

	/** @brief Named palettes in the same order as the lookup table below. */
	constexpr UI::MainTheme ClassicTheme{
		.primary = "\033[1;38;2;229;169;61m",
		.secondary = "\033[1;38;2;224;108;117m",
		.accent = "\033[1;38;2;198;120;221m",
		.muted = "\033[1;38;2;140;140;148m",
		.highlight = "\033[1;38;2;240;220;120m",
		.background = "\033[48;2;32;30;28m",
		.warning = "\033[1;38;2;255;152;72m",
		.alternateIndex = "\033[1;38;2;86;182;194m",
	};

	constexpr UI::MainTheme CrimsonTheme{
		.primary = "\033[1;38;2;232;84;84m",
		.secondary = "\033[1;38;2;240;140;110m",
		.accent = "\033[1;38;2;230;120;170m",
		.muted = "\033[1;38;2;165;120;120m",
		.highlight = "\033[1;38;2;255;205;200m",
		.background = "\033[48;2;34;14;16m",
		.warning = "\033[1;38;2;255;185;70m",
		.alternateIndex = "\033[1;38;2;70;190;190m",
	};

	constexpr UI::MainTheme DraculaTheme{
		.primary = "\033[1;38;2;189;147;249m",
		.secondary = "\033[1;38;2;255;121;198m",
		.accent = "\033[1;38;2;96;233;130m",
		.muted = "\033[1;38;2;110;128;185m",
		.highlight = "\033[1;38;2;241;250;140m",
		.background = "\033[48;2;28;30;40m",
		.warning = "\033[1;38;2;255;184;108m",
		.alternateIndex = "\033[1;38;2;0;134;57m",
	};

	constexpr UI::MainTheme ForestTheme{
		.primary = "\033[1;38;2;125;190;95m",
		.secondary = "\033[1;38;2;90;185;160m",
		.accent = "\033[1;38;2;190;230;120m",
		.muted = "\033[1;38;2;130;150;100m",
		.highlight = "\033[1;38;2;240;225;140m",
		.background = "\033[48;2;18;30;20m",
		.warning = "\033[1;38;2;235;170;70m",
		.alternateIndex = "\033[1;38;2;170;135;235m",
	};

	constexpr UI::MainTheme HighContrast{
		.primary = "\033[1;38;2;255;255;255m",
		.secondary = "\033[1;38;2;255;238;88m",
		.accent = "\033[1;38;2;90;230;240m",
		.muted = "\033[1;38;2;190;190;190m",
		.highlight = "\033[1;38;2;105;240;120m",
		.background = "\033[48;2;12;12;12m",
		.warning = "\033[1;38;2;255;160;70m",
		.alternateIndex = "\033[1;38;2;120;150;255m",
	};

	constexpr UI::MainTheme MidnightTheme{
		.primary = "\033[1;38;2;190;120;255m",
		.secondary = "\033[1;38;2;130;140;255m",
		.accent = "\033[1;38;2;240;140;220m",
		.muted = "\033[1;38;2;125;125;190m",
		.highlight = "\033[1;38;2;220;205;255m",
		.background = "\033[48;2;24;20;42m",
		.warning = "\033[1;38;2;255;175;110m",
		.alternateIndex = "\033[1;38;2;110;200;150m",
	};

	constexpr UI::MainTheme MonoTheme{
		.primary = "\033[1;38;2;255;255;255m",
		.secondary = "\033[1;38;2;180;180;180m",
		.accent = "\033[1;38;2;200;205;210m",
		.muted = "\033[1;38;2;95;95;95m",
		.highlight = "\033[1;38;2;210;210;210m",
		.background = "\033[48;2;40;40;40m",
		.warning = "\033[1;38;2;170;170;170m",
		.alternateIndex = "\033[1;38;2;130;130;130m",
	};

	constexpr UI::MainTheme NeonTheme{
		.primary = "\033[1;38;2;255;95;190m",
		.secondary = "\033[1;38;2;60;190;255m",
		.accent = "\033[1;38;2;140;255;80m",
		.muted = "\033[1;38;2;130;130;150m",
		.highlight = "\033[1;38;2;255;235;80m",
		.background = "\033[48;2;22;18;34m",
		.warning = "\033[1;38;2;255;170;60m",
		.alternateIndex = "\033[1;38;2;170;120;255m",
	};

	constexpr UI::MainTheme OceanTheme{
		.primary = "\033[1;38;2;90;165;245m",
		.secondary = "\033[1;38;2;80;205;215m",
		.accent = "\033[1;38;2;130;225;190m",
		.muted = "\033[1;38;2;110;140;175m",
		.highlight = "\033[1;38;2;160;225;245m",
		.background = "\033[48;2;16;30;46m",
		.warning = "\033[1;38;2;255;205;90m",
		.alternateIndex = "\033[1;38;2;255;130;90m",
	};

	constexpr UI::MainTheme PaperTheme{
		.primary = "\033[1;38;2;203;191;164m",
		.secondary = "\033[1;38;2;230;110;95m",
		.accent = "\033[1;38;2;180;145;225m",
		.muted = "\033[1;38;2;150;140;120m",
		.highlight = "\033[1;38;2;130;200;120m",
		.background = "\033[48;2;35;28;18m",
		.warning = "\033[1;38;2;235;160;70m",
		.alternateIndex = "\033[1;38;2;90;200;210m",
	};

	constexpr UI::MainTheme RetroTheme{
		.primary = "\033[1;38;2;240;178;60m",
		.secondary = "\033[1;38;2;214;120;60m",
		.accent = "\033[1;38;2;190;185;100m",
		.muted = "\033[1;38;2;140;115;85m",
		.highlight = "\033[1;38;2;255;214;120m",
		.background = "\033[48;2;34;24;14m",
		.warning = "\033[1;38;2;240;100;60m",
		.alternateIndex = "\033[1;38;2;90;160;230m",
	};

	constexpr UI::MainTheme SakuraTheme{
		.primary = "\033[1;38;2;240;150;190m",
		.secondary = "\033[1;38;2;235;120;105m",
		.accent = "\033[1;38;2;160;145;235m",
		.muted = "\033[1;38;2;160;140;152m",
		.highlight = "\033[1;38;2;110;200;150m",
		.background = "\033[48;2;30;20;35m",
		.warning = "\033[1;38;2;235;165;70m",
		.alternateIndex = "\033[1;38;2;90;200;220m",
	};

	constexpr UI::MainTheme SunsetTheme{
		.primary = "\033[1;38;2;245;150;70m",
		.secondary = "\033[1;38;2;232;92;92m",
		.accent = "\033[1;38;2;222;115;165m",
		.muted = "\033[1;38;2;178;128;102m",
		.highlight = "\033[1;38;2;255;196;170m",
		.background = "\033[48;2;38;22;22m",
		.warning = "\033[1;38;2;255;226;100m",
		.alternateIndex = "\033[1;38;2;80;190;200m",
	};

	constexpr UI::MainTheme TokyoNightTheme{
		.primary = "\033[1;38;2;135;175;255m",
		.secondary = "\033[1;38;2;224;82;151m",
		.accent = "\033[1;38;2;158;206;106m",
		.muted = "\033[1;38;2;115;127;183m",
		.highlight = "\033[1;38;2;224;175;104m",
		.background = "\033[48;2;26;27;38m",
		.warning = "\033[1;38;2;255;158;100m",
		.alternateIndex = "\033[1;38;2;31;173;104m",
	};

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
	std::string marked;
	appendText(marked, {"\001", BoldReset, "\002"});
	PromptBoldAlt = std::move(marked);
}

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

/**
 * Interactive Prompts & Input
 */

std::string_view getOperationColor(std::string_view operation) {
	using namespace UI::Palette;

	static constexpr std::pair<std::string_view, std::string_view> colors[] = {
		{"mount", Green}, {"cp", Green}, {"umount", Yellow}, {"mv", Yellow},
		{"write2usb", Yellow}, {"w2usb", Yellow}, {"rm", Red}, {"c2iso", Orange}
	};
	const auto it = std::ranges::find(colors, operation, &std::pair<std::string_view, std::string_view>::first);
	if (it != std::end(colors)) {
		return it->second;
	}
	return std::ranges::contains(imageFormats, operation, &ImageFormatInfo::operation) ? Orange : std::string_view{BoldReset};
}

/**
 * @brief Mark an escape sequence as nonprinting for the line editor.
 */
std::string promptColor(std::string_view code) {
	std::string marked;
	appendText(marked, {"\001", code, "\002"});
	return marked;
}

/**
 * @brief Map the active palette to the color roles used by synchronous renderers.
 *
 * Each @c pick call pairs the original screen color (first argument) with
 * the corresponding named palette role (second argument). The reset color
 * always restores the configured base foreground. The first displayed row
 * uses @c index and the second uses @c alternateIndex, repeating in pairs.
 *
 * @return Borrowed ANSI sequences without line-editor markers. Resolve them
 * again after appearance changes because updating @c UI::Palette::BoldReset
 * can invalidate views into its storage.
 */
UI::Theme getTheme() {
	using namespace UI::Palette;
	const bool original = globalTheme == "original";
	const auto& t = original ? OriginalTheme : *getActiveTheme();
	const auto pick = [original](std::string_view originalColor, std::string_view themeColor) {
		return original ? originalColor : themeColor;
	};

	return {
		.success = pick(Green, t.primary),
		.failure = pick(Red, t.secondary),
		.warning = pick(Yellow, t.warning),
		.label = pick(BoldReset, t.muted),
		.reset = BoldReset,

		.action = pick(Green, t.accent),
		.accent = pick(Blue, t.accent),
		.prompt = pick(Blue, t.muted),
		.heading = pick(Brown, t.muted),
		.data = pick(BoldReset, t.accent),

		.file = pick(Magenta, t.accent),
		.image = pick(Orange, t.highlight),
		.missing = pick(Purple, t.secondary),
		.imported = pick(Magenta, t.highlight),
		.command = pick(Blue, t.primary),

		.page = pick(DarkCyan, t.accent),
		.mount = pick(Blue, t.background),
		.index = pick(Red, t.secondary),
		.alternateIndex = pick(Green, t.alternateIndex),
		.bracketBg = pick(BGNavy, t.background),

		.databaseLabel = pick(Green, t.muted),
		.databasePath = pick(Orange, t.warning),
		.stringCache = pick(Cyan, t.alternateIndex),

		.completionHint = pick(Yellow, t.accent),
		.completionAction = pick(Purple, t.accent),
		.size = pick(Purple, t.highlight),
	};
}

/**
 * @brief Capture the colors needed by USB mapping, diagnostics and progress.
 *
 * The asynchronous writer can retain its screen after the caller returns.
 * Copy the selected roles from getTheme() so the screen owns its colors
 * even if the configured base foreground changes. Only the editor fields
 * use promptColor() to mark ANSI sequences as zero-width during input.
 *
 * @return An owning snapshot of the USB display and prompt styles.
 */
WriteTheme getWriteTheme() {
	const auto c = getTheme();
	return {
		.success = std::string(c.success),
		.failure = std::string(c.failure),
		.warning = std::string(c.warning),
		.label = std::string(c.label),
		.reset = std::string(c.reset),
		.file = std::string(c.file),
		.size = std::string(c.size),
		.editorPrompt = promptColor(c.prompt),
		.editorError = promptColor(c.failure),
		.editorReset = promptColor(c.reset),
	};
}
