// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file settingsEditor.cpp
 * @brief Interactive editing, persistence and reset of application settings.
 */

module isocmd.frontend.tui.config.settingsEditor;

import isocmd.backend.config.settings;
import isocmd.backend.threadpool.threadpool;
import isocmd.frontend.util.display.appearance;
import isocmd.frontend.util.display.diagnostics;

import isocmd.frontend.tui.list.resort;
import std;
import isocmd.frontend.tui.input.editorGuards;
import isocmd.backend.text.strings;
import isocmd.frontend.tui.info.help;
import isocmd.backend.platform.posix;
import isocmd.frontend.util.editor.lineEditor;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.util.editor.bindings.hotkeys;
import isocmd.frontend.util.editor.bindings.completion;
import isocmd.frontend.tui.input.parsing.tokenize;
import isocmd.frontend.util.prompts.pause;
import isocmd.frontend.util.prompts.resize;
import isocmd.frontend.util.terminal.syncOutput;
import isocmd.frontend.util.display.themes;
import isocmd.backend.ops.shared.results;

import isocmd.frontend.tui.nav.pagination;

/**
 * @brief Return false to abort the batch. Navigation updates the zero-based
 * cursor directly. A completed or skipped entry is erased by the caller.
 */
static bool editSetting(const std::string& configPath, const ConfigEntry& entry,
	std::vector<std::string>& errors, std::size_t& cursor, std::size_t total);

/**
 * Helpers local to the settings editor.
 */
namespace settings_ops {
	/**
	 * @brief Check the proposed value and let the user retry an invalid entry.
	 */
	template <typename ThemeType>
	bool validate(const ConfigEntry* entry, const std::string& newVal,
		const ThemeType& tc, const std::function<void()>& drawEdit) {
		if (entry->validate(newVal)) {
			return true;
		}

		auto render = [&] {
			SyncOutput sync;
			drawEdit();
			std::cout << "\n" << tc.error << "Invalid value: "
			          << tc.warning << "'" << newVal << "'" << tc.reset << "\n";
		};
		pressEnterToTryWithRepaint(render);
		return false;
	}

	/**
	 * @brief Apply a validated value; return false to retry if the pool could not grow.
	 */
	template <typename ThemeT>
	bool commitSetting(const std::string& configPath, const std::string& key,
		const std::string& newVal, ThemeT& tc,
		std::string& current, const std::function<void()>& drawEditCallback) {
		const bool capChanged = key == "combined_thread_cap" && current != newVal;
		ConfigCache::set(key, newVal);
		if (!applyConfigEffects(ConfigCache::values(), key)) {
			ConfigCache::set(key, current);
			auto render = [&] {
				SyncOutput sync;
				drawEditCallback();
				std::cout << "\n" << tc.error << "Unable to resize thread pool; setting unchanged."
				          << tc.reset << "\n";
			};
			pressEnterToTryWithRepaint(render);
			return false;
		}
		applyAppearanceSettings(ConfigCache::values(), key);

		current = ConfigCache::values().count(key) ? ConfigCache::values().at(key) : "";
		const auto failure = flushCache(configPath);
		if (failure) {
			std::cerr << formatConfigDiagnostic(*failure);
		}
		bool saved = !failure;

		tc = resolveOptionsTheme();

		auto render = [&] {
			SyncOutput sync;
			drawEditCallback();
			if (saved) {
				std::string message("\n");
				appendText(message, {tc.path, "✓ Updated and saved to: ", tc.reset, configPath, "\n"});
				std::cout << message;
			} else {
				std::cout << tc.warning << "\nWarning: " << tc.error
				          << "Setting update is memory-only (Disk write failed)."
				          << tc.reset << "\n";
			}
		};
		pressEnterToContinueWithRepaint(render);

		if (capChanged) {
			getStaticThreadPool().reapRetiredWorkers();
		} else if (key == "filenames_only") {
			sortAfterFilenamesOnlyFlag();
		}

		return true;
	}
} // namespace settings_ops

/**
 * Internal Editor Subsystems
 */

namespace {
	/**
	 * @brief Native line editor configuration, resize-aware prompting, and RAII state guards.
	 */
	namespace term {
		/**
		 * @brief Line-editor key handler that performs no action and returns success.
		 * @return Always `0`.
		 */
		int noopTabHandler(int, int) { return 0; }

		/**
		 * @brief Reads a line while registering a repaint callback for terminal resize events.
		 *
		 * @param prompt Formatted line editor prompt string.
		 * @param repaint Callback invoked on resize or editor redraw requests.
		 * @return Submitted line, or std::nullopt if no line is returned.
		 */
		EditorLine editLineWithRepaint(const std::string& prompt,
			const std::function<void()>& repaint) {
			SettingsEditorRepaint::set(repaint);
			EditorLine line = editLineWithResize(prompt, repaint);
			SettingsEditorRepaint::set(nullptr);
			return line;
		}

		/**
		 * @brief Borrow the configuration's immutable value list for Tab completion.
		 */
		void setupSettingLineEditor(std::size_t total, const ConfigEntry& entry) {
			reset_custom_keybindingsForSettingsEditor();
			const bool isNumeric = !entry.values;
			g_activeSettingValues = entry.values;
			editorCompletionHook = isNumeric ? nullptr : completeSettingValue;
			editorCompletionDisplayHook = displayCompletionMatches;
			editorBindKey('\t', isNumeric ? noopTabHandler : completePrompt);
			editorBindKey('\f', dismissCompletionListAndClearScreen);

			editorBindKeySequence("\033", exit_handler);
			if (total > 1) {
				editorBindKeySequence("\033[5~", pgup_handler);
				editorBindKeySequence("\033[6~", pgdn_handler);
			}
		}

		/**
		 * @brief Scope guard that restores history navigation and escape bindings on scope exit.
		 */
		struct NavBindGuard {
			/**
			 * @brief Whether Page Up/Page Down were rebound for batch navigation.
			 */
			bool on;

			/**
			 * @brief Restore normal paging and Escape bindings after a settings batch.
			 */
			~NavBindGuard() {
				if (on) {
					editorBindKeySequence("\033[5~", editorPreviousHistory);
					editorBindKeySequence("\033[6~", editorNextHistory);
				}
				editorBindKeySequence("\033", exit_handler);
			}
		};

		/**
		 * @brief Scope guard that clears active completion state and resets key bindings on exit.
		 */
		struct CompletionGuard {
			/**
			 * @brief Release the settings completion list and restore the editor callbacks.
			 */
			~CompletionGuard() {
				g_activeSettingValues = nullptr;
				editorCompletionHook = nullptr;
				editorCompletionDisplayHook = displayCompletionMatches;
				editorBindKey('\t', noopTabHandler);
				editorBindKey('\f', ignoreEditorKeybinding);
			}
		};
	} // namespace term

	/**
	 * @brief Terminal rendering routines for the settings list, edit view, prompts, and status
	 * messages.
	 */
	struct SettingsCategory {
		std::size_t begin, end;
	};

	std::vector<SettingsCategory> settingsCategories() {
		std::vector<SettingsCategory> categories;
		for (std::size_t i = 0; i < CONFIG_ORDERED_DEFAULTS.size(); ++i) {
			if (categories.empty() || !CONFIG_ORDERED_DEFAULTS[i].section.empty()) {
				categories.push_back({i, i + 1});
			} else {
				categories.back().end = i + 1;
			}
		}
		return categories;
	}

	namespace view {
		using ThemeColors = decltype(resolveOptionsTheme());

		/** @brief Shorten presentation labels without changing configuration keys. */
		std::string_view displayName(std::string_view key) {
			if (key == "combined_thread_cap") {
				return "pool";
			}
			if (key == "thread_cap_for_list_sorting") {
				return "sorting";
			}
			if (key == "thread_cap_for_list_filtering") {
				return "filtering";
			}
			if (key.starts_with("thread_cap_for_")) {
				key.remove_prefix(std::string_view("thread_cap_for_").size());
				return key;
			}
			for (std::string_view suffix : {"_history_lines", "_lists", "_list"}) {
				if (key.ends_with(suffix)) {
					key.remove_suffix(suffix.size());
					break;
				}
			}
			return key;
		}

		/** @brief Find the section heading for an entry in the ordered metadata. */
		std::string_view settingSection(const ConfigEntry& entry) {
			std::string_view section;
			for (const auto& candidate : CONFIG_ORDERED_DEFAULTS) {
				if (!candidate.section.empty()) {
					section = candidate.section;
				}
				if (candidate.key == entry.key) {
					return section;
				}
			}
			return {};
		}


		/**
		 * @brief Renders the main settings overview screen.
		 */
		struct SettingsScreen {
			/**
			 * @brief Path to the active configuration file.
			 */
			const std::string& configPath;

			/**
			 * @brief Resolved theme color palette.
			 */
			ThemeColors tc;
			const std::vector<SettingsCategory>& categories;
			std::vector<std::size_t> selectedCategories;
			std::vector<std::string> categoryErrors;

			/**
			 * @brief Returns the active value for a configuration entry from cache or default.
			 *
			 * @param entry Configuration metadata entry.
			 * @return Current value string.
			 */
			static std::string currentValue(const auto& entry) {
				return ConfigCache::values().count(entry.key)
					? ConfigCache::values().at(entry.key)
					: entry.defaultValue;
			}

			/**
			 * @brief Selects the ANSI color sequence for a 1-based row index.
			 *
			 * @param index 1-based row number in the settings table.
			 * @return Color escape sequence string view.
			 */
			std::string_view rowColor(int index) const {
				if (index == 1) {
					return UI::Palette::BoldReset;
				}
				if (index == 2) {
					return color;
				}
				return tc.data;
			}

			/**
			 * @brief Prints a locally numbered setting row with its original value color.
			 *
			 * @param index 1-based row number.
			 * @param entry Configuration metadata entry.
			 */
			void paintRow(int index, const auto& entry, int globalIndex, std::size_t width) const {
				const std::string val = currentValue(entry);
				const auto label = displayName(entry.key);
				std::cout << tc.warning << std::right << std::setw(2) << index << ". " << tc.reset
				          << tc.label << label << tc.reset
				          << std::string(width - label.size() + 2, ' ') << "= " << tc.reset
				          << rowColor(globalIndex) << val << tc.reset << "\n";
			}

			/**
			 * @brief Prints the category overview or selected categories and action hints.
			 */
			void paintBody() const {
				std::cout << "\n" << tc.accent << "=== Settings Editor ===\n\n" << tc.reset;
				std::cout << tc.warning << "Config File: " << tc.reset << configPath << "\n";

				if (selectedCategories.empty()) {
					std::size_t width = 0;
					for (const auto& group : categories) {
						width = std::max(width, CONFIG_ORDERED_DEFAULTS[group.begin].section.size());
					}
					std::cout << "\n";
					for (std::size_t i = 0; i < categories.size(); ++i) {
						const auto& group = categories[i];
						std::cout << tc.warning << std::right << std::setw(2) << i + 1 << ". " << tc.reset
						          << tc.label << CONFIG_ORDERED_DEFAULTS[group.begin].section << tc.reset
						          << std::string(width - CONFIG_ORDERED_DEFAULTS[group.begin].section.size() + 2, ' ')
						          << group.end - group.begin << " settings\n";
					}
					std::cout << "\n" << tc.accent << "Actions: " << tc.warning << "1-" << categories.size()
					          << tc.reset << " ↵ Open | " << tc.warning << "r" << tc.reset << " Reset all\n";
					return;
				}
				std::size_t width = 0;
				for (auto category : selectedCategories) {
					const auto& group = categories[category];
					for (auto i = group.begin; i < group.end; ++i) {
						width = std::max(width, displayName(CONFIG_ORDERED_DEFAULTS[i].key).size());
					}
				}
				int index = 0;
				for (auto category : selectedCategories) {
					const auto& group = categories[category];
					std::cout << tc.accent << "\n--- " << CONFIG_ORDERED_DEFAULTS[group.begin].section << " ---\n" << tc.reset;
					for (auto i = group.begin; i < group.end; ++i) {
						paintRow(++index, CONFIG_ORDERED_DEFAULTS[i], static_cast<int>(i + 1), width);
					}
				}
				std::cout << "\n" << tc.accent << "Actions: " << tc.warning << "1-" << index
				          << tc.reset << " ↵ Edit | " << tc.warning << "r" << tc.reset << " Reset selected\n";
			}

			/**
			 * @brief Synchronously clears the scroll buffer and draws the full settings screen.
			 */
			void draw() const {
				SyncOutput sync;
				clearScrollBuffer();
				if (!categoryErrors.empty()) {
					std::cout << "\n";
					for (const auto& error : categoryErrors) {
						std::cout << error << "\n";
					}
				}
				paintBody();
			}
		};

		/**
		 * @brief Builds the main editor selection prompt with line editor non-printing markers.
		 *
		 * @param tc Active theme color palette.
		 * @return Formatted prompt string.
		 */
		std::string buildMainPrompt(const ThemeColors& tc) {
			std::string prompt("\n");
			appendText(prompt, {UI::Palette::PromptIndexGreen, "IDX\001", tc.path, "\002 ↵ for ",
								UI::Palette::PromptYellow, "editor\001", tc.path, "\002, ? for help: \001",
								tc.reset, "\002"});
			return prompt;
		}

		/**
		 * @brief Builds the value-entry prompt for editing an individual setting.
		 * @tparam ThemeT Resolved theme color struct type.
		 * @param tc Active theme color palette.
		 * @return Formatted value prompt string.
		 */
		template <typename ThemeT>
		std::string buildValuePrompt(const ThemeT& tc) {
			std::string prompt("\001");
			appendText(prompt,
				{UI::Palette::idxGreen, "\002Value \001", tc.path, "\002↵ | ↵ \001",
					UI::Palette::Yellow, "\002Skip\001", tc.path, "\002: \001", tc.reset, "\002"});
			return prompt;
		}

		std::string_view resetQuestion(const SettingsScreen& screen) {
			return screen.selectedCategories.empty() ? "Reset all settings to default? (y/n): "
				: "Reset selected categories to default? (y/n): ";
		}

		/**
		 * @brief Draws the settings screen along with reset confirmation and persistence status.
		 *
		 * @param screen Settings screen state and theme.
		 * @param saved `true` if flushing default values to disk succeeded.
		 */
		void paintResetStatus(const SettingsScreen& screen, bool saved) {
			const auto& tc = screen.tc;
			SyncOutput sync;
			clearScrollBuffer();
			screen.paintBody();
			std::cout << color << "\n" << resetQuestion(screen) << "\n" << UI::Palette::BoldReset;

			std::cout << "\n" << tc.label << "[+] Defaults applied\n" << tc.reset;
			if (saved) {
				std::cout << tc.highlight << "[✔] Saved to disk\n" << tc.reset;
			} else {
				std::cout << tc.error << "[✗] Save failed\n" << tc.reset;
			}
		}

		/**
		 * @brief Displays a "no valid input" message and waits for Enter with resize repainting.
		 *
		 * @param tc Active theme color palette.
		 */
		void reportNoValidInput(const ThemeColors& tc) {
			auto render = [&] {
				SyncOutput sync;
				clearScrollBuffer();
				std::cout << "\n" << tc.error << "No valid input provided"
				          << tc.reset << "\n";
			};
			pressEnterToContinueWithRepaint(render);
		}

		/**
		 * @brief Prints and clears queued token/input error messages above the editor view.
		 *
		 * @param pendingErrors Mutable queue of error strings to flush.
		 */
		void flushPendingErrors(std::vector<std::string>& pendingErrors) {
			if (pendingErrors.empty()) {
				return;
			}

			std::cout << "\n";
			for (const auto& err : pendingErrors) {
				std::cout << err << "\n";
			}
			pendingErrors.clear();
		}

		/**
		 * @brief Aligns multi-line comment continuation lines with the `Description: ` label.
		 *
		 * @param comment Raw setting description comment.
		 * @return Indented description string suitable for terminal display.
		 */
		std::string formatDescriptionComment(const std::string& comment) {
			std::string displayComment = comment;
			const std::size_t cpos = displayComment.find("\n# ");
			if (cpos != std::string::npos) {
				displayComment.replace(cpos, 3, "\n             ");
			}
			return displayComment;
		}

		/**
		 * @brief Show the configured range or choices, wrapping after the seventh theme.
		 */
		void drawValidValuesSection(const ConfigEntry& entry, const ThemeColors& tc) {
			std::cout << tc.str << "Valid values: " << tc.reset;
			if (!entry.values) {
				std::cout << "numeric value (min - max: " << entry.minValue << " - " << entry.maxValue << ")\n";
				return;
			}
			const auto& choices = *entry.values;
			for (std::size_t i = 0; i < choices.size(); ++i) {
				if (i) {
					std::cout << (i == 7 && entry.key == "theme" ? ",\n               " : ", ");
				}
				std::cout << choices[i];
			}
			std::cout << "\n";
		}

		/**
		 * @brief Prints batch navigation controls when editing multiple settings.
		 * @tparam ThemeT Resolved theme color struct type.
		 * @param tc Active theme color palette.
		 * @param pos Current 1-based position in the batch.
		 * @param total Total items in the batch.
		 */
		template <typename ThemeT>
		void drawBatchNavigationFooter(const ThemeT& tc, std::size_t pos, std::size_t total) {
			if (total <= 1) {
				return;
			}

			std::cout << "\n" << tc.str;
			if (pos > 1) {
				std::cout << "[PgUp] Prev | ";
			}
			if (pos < total) {
				std::cout << "[PgDn] Next | ";
			}
			std::cout << "[g#] ↵ GoTo" << tc.reset << "\n";
		}

		/**
		 * @brief Render a single setting and consume any initial selection errors.
		 */
		void drawEditScreen(const ConfigEntry& entry, const std::string& current, const ThemeColors& tc,
			std::size_t pos, std::size_t total, std::vector<std::string>& pendingErrors) {
			const auto& key = entry.key;

			clearScrollBuffer();
			flushPendingErrors(pendingErrors);

			const auto currentColor = (key == "base") ? tc.reset
				: (key == "skin") ? color
			                                          : tc.highlight;

			std::cout << "\n" << tc.str << "=== Edit Setting ===";
			if (total > 1) {
				const auto batchBadgeColor = (globalTheme == "original") ? UI::Palette::DarkCyan : tc.highlight;
				std::cout << "  (" << batchBadgeColor
				          << pos << tc.str << "/" << tc.warning << total << tc.str << ")";
			}
			std::cout << "\n\n" << tc.reset;

			std::cout << tc.str << "Setting: " << tc.reset << tc.warning;
			const auto label = displayName(key);
			if (label != key) {
				std::cout << settingSection(entry) << " / ";
			}
			std::cout << label << tc.reset << "\n";
			std::cout << tc.str << "Current: " << tc.reset << currentColor << current << tc.reset << "\n";
			if (key == "combined_thread_cap") {
				std::cout << tc.str << "Size:    " << tc.reset;
				try {
					const auto size = getStaticThreadPool().threadCount();
					std::cout << tc.highlight << size;
				} catch (const std::exception&) {
					std::cout << tc.warning << "Unavailable";
				}
				std::cout << tc.reset << "\n";
			}
			std::cout << "\nDescription: " << formatDescriptionComment(entry.comment) << tc.reset << "\n\n";
			drawValidValuesSection(entry, tc);
			drawBatchNavigationFooter(tc, pos, total);
		}
	} // namespace view

	/**
	 * @brief High-level editor workflows for resetting defaults, batch editing, and input dispatch.
	 */
	namespace flow {
		/**
		 * @brief Checks whether a confirmation response represents an affirmative answer.
		 *
		 * @param answer Trimmed confirmation input.
		 * @return `true` for `"y"` or `"Y"`; `false` otherwise.
		 */
		bool isConfirmed(std::string_view answer) { return answer == "y" || answer == "Y"; }

		/**
		 * @brief Restores selected settings (or all settings from the overview) to defaults, reapplies effects, flushes disk, and reports
		 * status.
		 *
		 * @param screen Settings screen state updated with refreshed theme colors.
		 */
		void applyDefaultsAndReport(view::SettingsScreen& screen) {
			auto previous = ConfigCache::values();
			auto resetGroup = [](const SettingsCategory& group) {
				for (auto i = group.begin; i < group.end; ++i) {
					const auto& e = CONFIG_ORDERED_DEFAULTS[i];
					ConfigCache::set(e.key, e.defaultValue);
				}
			};
			if (screen.selectedCategories.empty()) {
				for (const auto& group : screen.categories) {
					resetGroup(group);
				}
			} else {
				for (auto category : screen.selectedCategories) {
					resetGroup(screen.categories[category]);
				}
			}
			if (!applyConfigEffects(ConfigCache::values())) {
				ConfigCache::replace(screen.configPath, std::move(previous));
				auto render = [&] {
					SyncOutput sync;
					screen.draw();
					std::cout << "\n" << screen.tc.error << "Unable to resize thread pool; settings unchanged."
					          << screen.tc.reset << "\n";
				};
				pressEnterToContinueWithRepaint(render);
				return;
			}
			applyAppearanceSettings(ConfigCache::values());
			screen.tc = resolveOptionsTheme();

			bool saved = false;
			{
				SyncOutput sync;
				const auto failure = flushCache(screen.configPath);
				if (failure) {
					std::cerr << formatConfigDiagnostic(*failure);
				}
				saved = !failure;
			}

			auto render = [&] { view::paintResetStatus(screen, saved); };
			pressEnterToContinueWithRepaint(render);
			if (previous.at("combined_thread_cap") != ConfigCache::values().at("combined_thread_cap")) {
				getStaticThreadPool().reapRetiredWorkers();
			}
		}

		/**
		 * @brief Prompts to reset selected categories or all settings to default values and executes reset if confirmed.
		 *
		 * @param screen Active settings screen state.
		 */
		void handleReset(view::SettingsScreen& screen) {
			reset_custom_keybindingsForSettingsEditor();
			std::string confirmPrompt("\n\001");
			appendText(confirmPrompt, {color, "\002", view::resetQuestion(screen), "\001",
			                           UI::Palette::BoldReset, "\002"});

			auto drawSettings = [&] { screen.draw(); };
			SyncOutput promptFrame;
			drawSettings();

			armPendingInputRestore();
			EditorLine confirmInput = term::editLineWithRepaint(confirmPrompt, drawSettings);
			editorStartupHook = nullptr;

			if (!confirmInput) {
				return;
			}
			if (!isConfirmed(trim(*confirmInput))) {
				return;
			}
			applyDefaultsAndReport(screen);
		}

		/**
		 * @brief Iteratively edits a sorted list of 1-based setting indices until complete or aborted.
		 *
		 * @param configPath Path to the configuration file.
		 * @param ordered Sorted 1-based setting indices to edit.
		 * @param inputErrors Tokenization errors from the initial selection line (shown on first pass).
		 */
		void runMultiEdit(const std::string& configPath, std::vector<int> ordered,
			std::vector<std::string> inputErrors) {
			std::size_t cursor = 0;
			while (!ordered.empty()) {
				const auto previous = cursor;
				const auto& entry = CONFIG_ORDERED_DEFAULTS[ordered[cursor] - 1];
				if (!editSetting(configPath, entry, inputErrors, cursor, ordered.size())) {
					break;
				}
				if (cursor != previous) {
					continue;
				}
				ordered.erase(ordered.begin() + cursor);
				if (cursor == ordered.size()) {
					cursor = 0;
				}
			}
		}

		/**
		 * @brief Parses setting indices/ranges from @p input and launches batch editing.
		 *
		 * @param screen Active settings screen state.
		 * @param input Trimmed user selection string.
		 */
		void handleSelection(const view::SettingsScreen& screen, const std::string& input) {
			std::vector<int> indices;
			for (auto category : screen.selectedCategories) {
				const auto& group = screen.categories[category];
				for (auto i = group.begin; i < group.end; ++i) {
					indices.push_back(static_cast<int>(i + 1));
				}
			}
			std::vector<std::string> slots(indices.size());
			std::unordered_set<int> choices;

			tokenizeInput(input, slots, choices);

			const std::vector<std::string> inputErrors(
				verboseResults.view().uniqueErrorTokenMessages.begin(),
				verboseResults.view().uniqueErrorTokenMessages.end());

			if (choices.empty()) {
				if (!inputErrors.empty()) {
					view::reportNoValidInput(screen.tc);
				}
				return;
			}

			std::vector<int> ordered;
			ordered.reserve(choices.size());
			for (std::size_t i = 0; i < slots.size(); ++i) {
				const auto index = static_cast<int>(i + 1);
				if (choices.contains(index)) {
					ordered.push_back(indices[i]);
				}
			}
			runMultiEdit(screen.configPath, std::move(ordered), inputErrors);
		}

		/**
		 * @brief Dispatches main-menu commands (`?`, `r`/`R`, or numeric selection tokens).
		 *
		 * @param screen Active settings screen state.
		 * @param input Trimmed input line from the main settings prompt.
		 */
		void handleMainInput(view::SettingsScreen& screen, const std::string& input) {
			if (input == "?") {
				helpSettingsEditor(!screen.selectedCategories.empty());
				return;
			}
			if (input == "r" || input == "R") {
				handleReset(screen);
				return;
			}
			if (!screen.selectedCategories.empty()) {
				handleSelection(screen, input);
				return;
			}
			if (input.empty()) {
				return;
			}
			std::unordered_set<int> choices;
			tokenizeInput(input, std::vector<std::string>(screen.categories.size()), choices);
			if (choices.empty()) {
				view::reportNoValidInput(screen.tc);
				return;
			}
			const auto& errors = verboseResults.view().uniqueErrorTokenMessages;
			screen.categoryErrors.assign(errors.begin(), errors.end());
			for (std::size_t i = 0; i < screen.categories.size(); ++i) {
				if (choices.contains(static_cast<int>(i + 1))) {
					screen.selectedCategories.push_back(i);
				}
			}
		}
	} // namespace flow
} // namespace

/**
 * Public Entry Points
 */

/**
 * @brief Edit one selected setting, keeping invalid and same-page jumps in the current prompt.
 */
static bool editSetting(const std::string& configPath, const ConfigEntry& entry,
	std::vector<std::string>& pendingErrors, std::size_t& cursor, std::size_t total) {
	auto tc = resolveOptionsTheme();
	const auto& key = entry.key;
	const auto pos = cursor + 1;

	term::NavBindGuard navGuard{total > 1};
	term::CompletionGuard completionGuard;
	EditorCompletionModeGuard completeModeGuard;
	RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = 0;

	auto current = view::SettingsScreen::currentValue(entry);

	auto drawEdit = [&] {
		view::drawEditScreen(entry, current, tc, pos, total, pendingErrors);
	};

	auto repaintEditOnResize = [&] {
		SyncOutput sync;
		drawEdit();
		std::cout << "\n";
		repaintCompletionListing();
		std::cout << "\033[A";
	};

	while (true) {
		resetLineEditorPagination();
		term::setupSettingLineEditor(total, entry);

		SyncOutput promptFrame;
		drawEdit();
		std::cout << "\n";

		const std::string prompt = view::buildValuePrompt(tc);
		EditorLine rawInput = term::editLineWithRepaint(prompt, repaintEditOnResize);

		armPendingInputRestore();
		editorStartupHook = nullptr;

		if (!rawInput || (*rawInput)[0] == 27) {
			return false;
		}

		const auto newVal = trim(*rawInput);
		const auto& command = newVal.starts_with('g') ? newVal : *rawInput;
		if (navigatePage(command, total, cursor) != PageAction::Input) {
			RetainAndRestoreLineEditorBuffer::clearPendingInput();
			if (cursor != pos - 1) {
				return true;
			}
			continue;
		}
		if (newVal.empty()) {
			return true;
		}
		if (!settings_ops::validate(&entry, newVal, tc, drawEdit)) {
			continue;
		}
		if (settings_ops::commitSetting(configPath, key, newVal, tc, current, drawEdit)) {
			return true;
		}
	}
}

/**
 * @brief Runs the interactive configuration editor.
 *
 * Displays a category menu derived from configuration sections, then lets the
 * user edit continuously numbered entries across selected categories. Escape returns to categories; reset applies to selected categories or all settings from the category menu.
 *
 * - **Input:** the native line editor accepts individual selections and tokenized
 *   multi-selections; per-setting validation is handled by @c editSetting.
 * - **Multi-selection navigation:** when several settings are selected, they
 *   are edited one screen at a time. A blank Enter skips the current setting
 *   and a valid value (even one equal to the current value) is saved; either
 *   way the setting is removed from the loop. The loop ends on Esc / Ctrl+D
 *   or once every selected setting has been updated or skipped. PgDn / PgUp
 *   move to the next / previous selected setting without wrapping: at either
 *   end the key is ignored and the matching footer hint is hidden.
 * - **Handled settings leave the loop:** once a setting has been updated
 *   or skipped it is removed from
 *   the selection, so the "(n/total)" indicator, PgUp / PgDn navigation and
 *   "g#" numbering only cover the settings that have not been handled yet.
 *   After either result the loop continues with the setting that followed
 *   the removed one (wrapping to the first remaining one) and ends only when
 *   no setting is left. Settings reached only by navigation (PgUp / PgDn /
 *   g#) stay in the loop.
 * - **Input errors:** token errors from a multi-selection are passed to the
 *   first @c editSetting call and printed above its "Edit Setting" header.
 *   Mixed category selections display the same token errors above the selected settings.
 *   If the input produced only errors and no valid selection, the errors are
 *   listed followed by "No valid input provided", and the editor returns to
 *   the main prompt.
 * - **Persistence:** edits update the in-memory cache and runtime state, then
 *   attempt to write the configuration file. Resetting settings follows
 *   the same sequence after confirmation.
 * - **Terminal cleanup:** a local scope guard restores the settings-editor
 *   keybindings on every exit path.
 * - **Signals:** SIGINT is set to @c SIG_IGN for the duration of the editor.
 *   The previous disposition is @b not restored on exit; this matches the
 *   program-wide policy of ignoring Ctrl+C once the interactive UI is up.
 * - **Resize handling:** every screen shares @c view::SettingsScreen::paintBody,
 *   so a resize repaints the full settings view rather than just the last
 *   message. @c view::SettingsScreen::draw is the repaint callback for both the
 *   main prompt and the reset confirmation, and @c view::paintResetStatus serves
 *   the post-reset status screen while @c view::reportNoValidInput serves the
 *   "No valid input provided" screen. Once a reset is requested, the screen
 *   is repainted without the main prompt line, and neither that line nor the
 *   confirmation line is re-echoed afterwards.
 * - **Clear handling:** <kbd>Ctrl+L</kbd> is bound only on the per-setting
 *   value prompt in @c editSetting, where it dismisses any completion list and
 *   repaints the edit screen via @c term::editLineWithRepaint. The binding is
 *   released when @c editSetting returns, so it is not active on the main
 *   settings prompt or the reset confirmation.
 *
 * @param configPath Configuration file used to load and save settings.
 */
void interactiveConfigEditor(const std::string& configPath) {
	PendingLineEditorTextClearGuard pendingTextGuard;

	// Restore editor shortcuts when leaving the settings menu.
	struct SettingsGuard {
		// Reset the keyboard shortcuts installed for the settings menu.
		~SettingsGuard() {
			reset_custom_keybindingsForSettingsEditor();
		}
	} guard;

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	syncCache(configPath);
	const auto categories = settingsCategories();
	std::vector<std::size_t> selectedCategories;
	std::vector<std::string> categoryErrors;

	while (true) {
		verboseResults.clearInputErrors();
		view::SettingsScreen screen{configPath, resolveOptionsTheme(), categories, selectedCategories, std::move(categoryErrors)};

		auto drawSettings = [&] { screen.draw(); };
		SyncOutput promptFrame;
		drawSettings();

		setup_custom_keybindingsForSettingsEditor();

		const std::string prompt = view::buildMainPrompt(screen.tc);
		armPendingInputRestore();
		EditorLine rawInput = term::editLineWithRepaint(prompt, drawSettings);
		editorStartupHook = nullptr;

		if (!rawInput) {
			break;
		}

		const std::string input = trim(*rawInput);
		if (input == "\x1b") {
			categoryErrors.clear();
			if (!selectedCategories.empty()) {
				selectedCategories.clear();
				continue;
			}
			break;
		}

		screen.categoryErrors.clear();
		flow::handleMainInput(screen, input);
		categoryErrors = std::move(screen.categoryErrors);
		selectedCategories = std::move(screen.selectedCategories);
	}
}
