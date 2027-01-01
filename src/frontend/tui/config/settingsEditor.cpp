// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file settingsEditor.cpp
 * @brief Interactive editing, persistence and reset of application settings.
 */

module isocmd.frontend.tui.config.settingsEditor;

import isocmd.backend.config.settings;
import isocmd.backend.config.paths;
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
	constexpr std::string_view limitNotice =
		"Database limit not applied. Restore config access and restart.";

	/** @brief A failed config read leaves the effective database limit unknown. */
	bool limitUnavailable(std::string_view key) {
		return key == "capacity" && GlobalState::maxDatabaseSize.load(std::memory_order_relaxed) == 0;
	}

	/**
	 * @brief Check the proposed value and let the user retry an invalid entry.
	 */
	bool validate(const ConfigEntry* entry, const std::string& newVal,
		const UI::Theme& tc, const std::function<void()>& drawEdit) {
		if (entry->validate(newVal)) {
			return true;
		}

		auto render = [&] {
			SyncOutput sync;
			drawEdit();
			std::cout << "\n" << tc.failure << "Invalid value: "
			          << tc.warning << "'" << newVal << "'" << tc.reset << "\n";
		};
		pressEnterToTryWithRepaint(render);
		return false;
	}

	/**
	 * @brief Apply a validated value; return false to retry if the pool could not grow.
	 */
	bool commitSetting(const std::string& configPath, const std::string& key,
		const std::string& newVal, UI::Theme& tc,
		std::string& current, const std::function<void()>& drawEditCallback) {
		if (limitUnavailable(key)) {
			auto render = [&] {
				SyncOutput sync;
				drawEditCallback();
				std::cout << "\n" << tc.warning << limitNotice << tc.reset << "\n";
			};
			pressEnterToContinueWithRepaint(render);
			return true;
		}
		const bool capChanged = key == "combined_thread_cap" && current != newVal;
		ConfigCache::set(key, newVal);
		if (!applyConfigEffects(ConfigCache::values(), key)) {
			ConfigCache::set(key, current);
			auto render = [&] {
				SyncOutput sync;
				drawEditCallback();
				std::cout << "\n" << tc.failure << "Unable to resize thread pool; setting unchanged."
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

		tc = getTheme();

		auto render = [&] {
			SyncOutput sync;
			drawEditCallback();
			if (saved) {
				std::string message("\n");
				appendText(message, {tc.prompt, "✓ Updated and saved to: ", tc.reset, configPath, "\n"});
				std::cout << message;
			} else {
				std::cout << tc.warning << "\nWarning: " << tc.failure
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
		/** @brief Shorten presentation labels without changing configuration keys. */
		std::string_view displayName(std::string_view key) {
			if (key == "folder_path_history_lines") {
				return "folder";
			}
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
			UI::Theme tc;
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
				if (settings_ops::limitUnavailable(entry.key)) {
					return "N/A";
				}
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
		std::string buildMainPrompt(const UI::Theme& tc) {
			std::string prompt("\n");
			appendText(prompt, {UI::Palette::PromptIndexGreen, "IDX\001", tc.prompt, "\002 ↵ for ",
								UI::Palette::PromptYellow, "editor\001", tc.prompt, "\002, ? for help: \001",
								tc.reset, "\002"});
			return prompt;
		}

		/**
		 * @brief Builds the value-entry prompt for editing an individual setting.
		 * @param tc Active theme color palette.
		 * @return Formatted value prompt string.
		 */
		std::string buildValuePrompt(const UI::Theme& tc) {
			std::string prompt("\001");
			appendText(prompt,
				{UI::Palette::idxGreen, "\002Value \001", tc.prompt, "\002↵ | ↵ \001",
					UI::Palette::Yellow, "\002Skip\001", tc.prompt, "\002: \001", tc.reset, "\002"});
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
		 * @param skippedLimit Whether the requested reset excluded an unavailable limit.
		 */
		void paintResetStatus(const SettingsScreen& screen, bool saved, bool skippedLimit) {
			const auto& tc = screen.tc;
			SyncOutput sync;
			clearScrollBuffer();
			screen.paintBody();
			std::cout << color << "\n" << resetQuestion(screen) << "\n" << UI::Palette::BoldReset;

			if (skippedLimit) {
				std::cout << "\n" << tc.warning << settings_ops::limitNotice << tc.reset << "\n";
			} else {
				std::cout << "\n" << tc.label << "[+] Defaults applied\n" << tc.reset;
			}
			if (saved) {
				std::cout << tc.action << "[✔] Saved to disk\n" << tc.reset;
			} else {
				std::cout << tc.failure << "[✗] Save failed\n" << tc.reset;
			}
		}

		/**
		 * @brief Displays a "no valid input" message and waits for Enter with resize repainting.
		 *
		 * @param tc Active theme color palette.
		 */
		void reportNoValidInput(const UI::Theme& tc) {
			auto render = [&] {
				SyncOutput sync;
				clearScrollBuffer();
				std::cout << "\n" << tc.failure << "No valid input provided"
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
		void drawValidValuesSection(const ConfigEntry& entry, const UI::Theme& tc) {
			std::cout << tc.heading << "Valid values: " << tc.reset;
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
		 * @param tc Active theme color palette.
		 * @param pos Current 1-based position in the batch.
		 * @param total Total items in the batch.
		 */
		void drawBatchNavigationFooter(const UI::Theme& tc, std::size_t pos, std::size_t total) {
			if (total <= 1) {
				return;
			}

			std::cout << "\n" << tc.heading;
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
		void drawEditScreen(const ConfigEntry& entry, const std::string& current, const UI::Theme& tc,
			std::size_t pos, std::size_t total, std::vector<std::string>& pendingErrors) {
			const auto& key = entry.key;

			clearScrollBuffer();
			flushPendingErrors(pendingErrors);

			const auto currentColor = (key == "base") ? tc.reset
				: (key == "skin") ? color
			                                          : tc.action;

			std::cout << "\n" << tc.heading << "=== Edit Setting ===";
			if (total > 1) {
				const auto batchBadgeColor = tc.page;
				std::cout << "  (" << batchBadgeColor
				          << pos << tc.heading << "/" << tc.warning << total << tc.heading << ")";
			}
			std::cout << "\n\n" << tc.reset;

			std::cout << tc.heading << "Setting: " << tc.reset << tc.warning;
			const auto label = displayName(key);
			if (label != key || settingSection(entry) == "Database") {
				std::cout << settingSection(entry) << " / ";
			}
			std::cout << label << tc.reset << "\n";
			std::cout << tc.heading << "Current: " << tc.reset << currentColor << current << tc.reset << "\n";
			if (key == "combined_thread_cap") {
				std::cout << tc.heading << "Size:    " << tc.reset;
				try {
					const auto size = getStaticThreadPool().threadCount();
					std::cout << tc.action << size;
				} catch (const std::exception&) {
					std::cout << tc.warning << "N/A";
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
			bool skippedLimit = false;
			auto resetGroup = [&skippedLimit](const SettingsCategory& group) {
				for (auto i = group.begin; i < group.end; ++i) {
					const auto& e = CONFIG_ORDERED_DEFAULTS[i];
					if (settings_ops::limitUnavailable(e.key)) {
						skippedLimit = true;
						continue;
					}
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
					std::cout << "\n" << screen.tc.failure << "Unable to resize thread pool; settings unchanged."
					          << screen.tc.reset << "\n";
				};
				pressEnterToContinueWithRepaint(render);
				return;
			}
			applyAppearanceSettings(ConfigCache::values());
			screen.tc = getTheme();

			bool saved = false;
			{
				SyncOutput sync;
				const auto failure = flushCache(screen.configPath);
				if (failure) {
					std::cerr << formatConfigDiagnostic(*failure);
				}
				saved = !failure;
			}

			auto render = [&] { view::paintResetStatus(screen, saved, skippedLimit); };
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

		/** @brief Resolve either menu in display order, retaining errors alongside valid selections. */
		void handleSelection(view::SettingsScreen& screen, const std::string& input) {
			const bool categories = screen.selectedCategories.empty();
			std::vector<int> indices;
			for (auto category : screen.selectedCategories) {
				const auto& group = screen.categories[category];
				for (auto i = group.begin; i < group.end; ++i) {
					indices.push_back(static_cast<int>(i + 1));
				}
			}
			std::unordered_set<int> choices;
			tokenizeInput(input, categories ? screen.categories.size() : indices.size(), choices);
			const auto& errors = verboseResults.view().uniqueErrorTokenMessages;
			if (choices.empty()) {
				if (categories || !errors.empty()) {
					view::reportNoValidInput(screen.tc);
				}
				return;
			}

			std::vector<int> ordered(choices.begin(), choices.end());
			std::ranges::sort(ordered);
			if (categories) {
				screen.categoryErrors.assign(errors.begin(), errors.end());
				for (int index : ordered) {
					screen.selectedCategories.push_back(index - 1);
				}
			} else {
				for (int& index : ordered) {
					index = indices[index - 1];
				}
				runMultiEdit(screen.configPath, std::move(ordered), {errors.begin(), errors.end()});
			}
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
			if (!input.empty() || !screen.selectedCategories.empty()) {
				handleSelection(screen, input);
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
	auto tc = getTheme();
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
 * @brief The category and setting menus share one input loop. Escape backs out one level.
 * Batch navigation keeps unhandled entries in display order. Saving or skipping removes
 * the current entry, while page movement alone retains it. Keep mixed-selection errors
 * for the first edit. Restore bindings on every exit and leave SIGINT ignored in the UI.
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
		view::SettingsScreen screen{configPath, getTheme(), categories, selectedCategories, std::move(categoryErrors)};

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
