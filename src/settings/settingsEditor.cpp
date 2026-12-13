// SPDX-License-Identifier: GPL-3.0-or-later

module isocmd.settings.settings;

import std;
import isocmd.ui.info.help;
import isocmd.platform.posix;
import isocmd.input.lineEditor.lineEditor;
import isocmd.core.paths;
import isocmd.input.lineEditor.inputHandling;
import isocmd.input.terminalControl;
import isocmd.input.lineEditor.promptCompletion;
import isocmd.input.tokenize;
import isocmd.ui.interface.pausePrompts;
import isocmd.ui.display.lineEditorResize;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.display.themes;
import isocmd.ui.info.verbose;
import isocmd.util.sort;

// Declarations used only by this file (moved out of the module interface).
EditNav editSetting(const std::string& configPath, const std::string& key,
                    const std::vector<std::string>& inputErrors,
                    std::size_t pos, std::size_t total);

// Helpers local to the settings editor.
namespace settings_ops {

	inline std::string resolveCurrent(const std::string& key, const ConfigEntry* entry) {

		auto it = ConfigCaches::g_configCache.find(key);
		if (it != ConfigCaches::g_configCache.end()) {
			return it->second;
		}
		return entry->defaultValue;

	}

	template <typename ThemeType>
	bool validate(const ConfigEntry* entry, const std::string& newVal,
	              const ThemeType& tc, const std::function<void()>& drawEdit) {

		if (!entry->validate || entry->validate(newVal)) {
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

	template <typename ThemeT>
	bool commitSetting(const std::string& configPath, const std::string& key,
	                   const std::string& newVal, ThemeT& tc,
	                   std::string& current, const std::function<void()>& drawEditCallback) {

		ConfigCaches::g_configCache[key] = newVal;
		applyConfigEffects(ConfigCaches::g_configCache, key);

		current = ConfigCaches::g_configCache.count(key) ? ConfigCaches::g_configCache[key] : "";
		bool saved = flushCache(configPath);

		tc = resolveOptionsTheme();

		auto render = [&] {

			SyncOutput sync;
			drawEditCallback();
			if (saved) {
				std::string message("\n");
				message.append(tc.path).append("✓ Updated and saved to: ")
				       .append(tc.reset).append(configPath).append("\n");
				std::cout << message;
			} else {
				std::cout << tc.warning << "\nWarning: " << tc.error
				          << "Setting update is memory-only (Disk write failed)."
				          << tc.reset << "\n";
			}

		};
		pressEnterToContinueWithRepaint(render);

		if (key == "filenames_only") {
			sortAfterFilenamesOnlyFlag();
		}

		return saved;

	}

} // namespace settings_ops

// ============================================================================
// Internal Editor Subsystems
// ============================================================================

namespace {

	/// Batch edit navigation parsing and queue index progression.
	namespace nav {

		/// 1-based target index parsed from a `g<number>` jump command.
		std::size_t gotoPos = 0;

		/**
		 * @brief Translates special navigation keys or jump commands into an `EditNav` action.
		 * @param s Raw line editor input string or key token (`"PgUp"`, `"PgDn"`, etc.).
		 * @param pos Current 1-based position within the batch queue.
		 * @param total Total number of items in the batch queue.
		 * @param newVal Trimmed input text used to detect `g<number>` jump syntax.
		 * @return Navigation action if matched; `std::nullopt` for standard value/command input.
		 */
		std::optional<EditNav> handleInput(const std::string_view& s, std::size_t pos, std::size_t total,
		                                   const std::string& newVal) {

			if (s == "PgUp" || s == "PgDn") {
				RetainAndRestoreLineEditorBuffer::g_editorPendingText.clear();

				if (s == "PgDn") {
					return (pos < total) ? EditNav::Next : EditNav::Handled;
				}
				return (pos > 1) ? EditNav::Prev : EditNav::Handled;
			}

			if (newVal.size() >= 2 && newVal[0] == 'g' &&
			    std::isdigit(static_cast<unsigned char>(newVal[1]))) {
				RetainAndRestoreLineEditorBuffer::g_editorPendingText.clear();
				try {
					const std::size_t target = std::stoul(newVal.substr(1));
					if (target >= 1 && target <= total && target != pos) {
						gotoPos = target;
						return EditNav::GoTo;
					}
				} catch (...) {
				}
				return EditNav::Handled;
			}

			return std::nullopt;

		}

		/**
		 * @brief Removes the item at @p i from @p ordered and wraps the index if needed.
		 * @param ordered Remaining 1-based setting indices in the batch queue.
		 * @param i In/out index into @p ordered.
		 * @return `true` if no items remain in @p ordered; `false` otherwise.
		 */
		bool removeHandled(std::vector<int>& ordered, std::size_t& i) {

			ordered.erase(ordered.begin() + static_cast<std::ptrdiff_t>(i));
			if (ordered.empty()) {
				return true;
			}
			if (i >= ordered.size()) {
				i = 0;
			}
			return false;

		}

		/**
		 * @brief Updates batch queue state according to the navigation result from `editSetting`.
		 * @param r Navigation result returned by the setting editor.
		 * @param ordered Mutable list of remaining 1-based setting indices.
		 * @param i In/out current index within @p ordered.
		 * @return `true` when the batch edit loop should exit; `false` to continue.
		 */
		bool advance(EditNav r, std::vector<int>& ordered, std::size_t& i) {

			const std::size_t n = ordered.size();
			switch (r) {
				case EditNav::Advance:
				case EditNav::Updated:
				    return removeHandled(ordered, i);
				case EditNav::Next:
				    if (i + 1 < n) {
						++i;
					}
					return false;
				case EditNav::Prev:
				    if (i > 0) {
						--i;
					}
					return false;
				case EditNav::GoTo:
				    if (gotoPos >= 1 && gotoPos <= n) {
						i = gotoPos - 1;
					}
					return false;
				case EditNav::Abort:
				    return true;
				case EditNav::Handled:
				    break;
			}
			return false;

		}

	} // namespace nav

	/// Native line editor configuration, resize-aware prompting, and RAII state guards.
	namespace term {

		/**
		 * @brief Line-editor key handler that performs no action and returns success.
		 * @return Always `0`.
		 */
		int noopTabHandler(int, int) {

			return 0;

		}

		/**
		 * @brief Reads a line while registering a repaint callback for terminal resize events.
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
		 * @brief Configures completion, tab/form-feed keys, and batch navigation bindings.
		 * @param total Number of items in the current edit batch (`> 1` enables Page Up/Page Down).
		 * @param isNumeric `true` if the setting expects a numeric value rather than enumerated choices.
		 * @param validValues Allowed discrete values for completion when non-empty.
		 */
		void setupSettingLineEditor(std::size_t total, bool isNumeric,
		                          std::vector<std::string>& validValues) {

			reset_custom_keybindingsForSettingsEditor();

			g_activeSettingValues = validValues.empty() ? nullptr : &validValues;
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

		/// Scope guard that restores history navigation and escape bindings on scope exit.
		struct NavBindGuard {
			bool on; ///< Whether Page Up/Page Down were rebound for batch navigation.

			~NavBindGuard() {

				if (on) {
					editorBindKeySequence("\033[5~", editorPreviousHistory);
					editorBindKeySequence("\033[6~", editorNextHistory);
				}
				editorBindKeySequence("\033", exit_handler);

			}
		};

		/// Scope guard that clears active completion state and resets key bindings on exit.
		struct CompletionGuard {
			~CompletionGuard() {

				g_activeSettingValues = nullptr;
				editorCompletionHook = nullptr;
				editorCompletionDisplayHook = displayCompletionMatches;
				editorBindKey('\t', noopTabHandler);
				editorBindKey('\f', ignoreEditorKeybinding);

			}
		};

		/// Scope guard that preserves and restores line editor completion mode flags.
		struct CompleteModeGuard {
			int saved = RetainAndRestoreLineEditorBuffer::g_editorCompletionMode;

			~CompleteModeGuard() {

				RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = saved;

			}
		};

	} // namespace term

	/// Terminal rendering routines for the settings list, edit view, prompts, and status messages.
	namespace view {

		using ThemeColors = decltype(resolveOptionsTheme());

		/// Renders the main settings overview screen.
		struct SettingsScreen {
			const std::string& configPath; ///< Path to the active configuration file.
			ThemeColors tc;                ///< Resolved theme color palette.

			/**
			 * @brief Returns the active value for a configuration entry from cache or default.
			 * @param entry Configuration metadata entry.
			 * @return Current value string.
			 */
			static std::string currentValue(const auto& entry) {

				return ConfigCaches::g_configCache.count(entry.key)
				           ? ConfigCaches::g_configCache[entry.key]
				           : entry.defaultValue;

			}

			/**
			 * @brief Selects the ANSI color sequence for a 1-based row index.
			 * @param index 1-based row number in the settings table.
			 * @return Color escape sequence string view.
			 */
			std::string_view rowColor(int index) const {

				if (index == 1) return UI::Palette::BoldReset;
				if (index == 2) return color;
				return tc.data;

			}

			/**
			 * @brief Prints a single numbered setting row and optional section header.
			 * @param index 1-based row number.
			 * @param entry Configuration metadata entry.
			 */
			void paintRow(int index, const auto& entry) const {

				if (!entry.section.empty()) {
					std::cout << tc.accent << "\n--- " << entry.section << " ---\n" << tc.reset;
				}
				const std::string val = currentValue(entry);
				std::cout << tc.warning << std::right << std::setw(2) << index << ". " << tc.reset
				          << tc.label << std::left << std::setw(32) << entry.key << tc.reset
				          << "= " << tc.reset
				          << rowColor(index) << val << tc.reset << "\n";

			}

			/// Prints the header, config path, all setting rows, and action hints.
			void paintBody() const {

				std::cout << "\n" << tc.accent << "=== Settings Editor ===\n\n" << tc.reset;
				std::cout << tc.warning << "Config File: " << tc.reset << configPath << "\n";

				int index = 1;
				for (const auto& entry : CONFIG_ORDERED_DEFAULTS) {
					paintRow(index++, entry);
				}
				std::cout << "\n" << tc.accent << "Actions: " << tc.warning << "1-" << (index - 1)
				          << tc.reset << " ↵ Edit | " << tc.warning << "r" << tc.reset << " Reset\n";

			}

			/// Synchronously clears the scroll buffer and draws the full settings screen.
			void draw() const {

				SyncOutput sync;
				clearScrollBuffer();
				paintBody();

			}
		};

		/**
		 * @brief Builds the main editor selection prompt with line editor non-printing markers.
		 * @param tc Active theme color palette.
		 * @return Formatted prompt string.
		 */
		std::string buildMainPrompt(const ThemeColors& tc) {

			std::string prompt("\n");
			prompt
			    .append(UI::Palette::PromptIndexGreen)
			    .append("IDX\001")
			    .append(tc.path)
			    .append("\002 ↵ for ")
			    .append(UI::Palette::PromptYellow)
			    .append("editor\001")
			    .append(tc.path)
			    .append("\002, ? for help: \001")
			    .append(tc.reset)
			    .append("\002");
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
			prompt
			    .append(UI::Palette::idxGreen)
			    .append("\002Value \001")
			    .append(tc.path)
			    .append("\002↵ | ↵ \001")
			    .append(UI::Palette::Yellow)
			    .append("\002Skip\001")
			    .append(tc.path)
			    .append("\002: \001")
			    .append(tc.reset)
			    .append("\002");
			return prompt;

		}

		/**
		 * @brief Draws the settings screen along with reset confirmation and persistence status.
		 * @param screen Settings screen state and theme.
		 * @param saved `true` if flushing default values to disk succeeded.
		 */
		void paintResetStatus(const SettingsScreen& screen, bool saved) {

			const auto& tc = screen.tc;
			SyncOutput sync;
			clearScrollBuffer();
			screen.paintBody();
			std::cout << color << "\nReset all settings to default? (y/n): \n" << UI::Palette::BoldReset;

			std::cout << "\n" << tc.label << "[+] Defaults applied\n" << tc.reset;
			if (saved) {
				std::cout << tc.highlight << "[✔] Saved to disk\n" << tc.reset;
			} else {
				std::cout << tc.error << "[✗] Save failed\n" << tc.reset;
			}

		}

		/**
		 * @brief Displays a "no valid input" message and waits for Enter with resize repainting.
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
		 * @brief Prints valid values, numeric range bounds, or description fallback for a setting.
		 * @tparam ThemeT Resolved theme color struct type.
		 * @param key Configuration setting key.
		 * @param tc Active theme color palette.
		 * @param entry Metadata entry for numeric min/max bounds.
		 * @param validValues Explicit allowed values when enumerated.
		 * @param isNumeric `true` if the setting accepts a numeric value.
		 */
		template <typename ThemeT>
		void drawValidValuesSection(const std::string& key, const ThemeT& tc,
		                            const ConfigEntry* entry,
		                            const std::vector<std::string>& validValues,
		                            bool isNumeric) {

			std::cout << tc.str << "Valid values: " << tc.reset;
			if (!validValues.empty()) {
				const std::size_t wrapAfter = (key == "theme") ? 7 : validValues.size();
				for (std::size_t k = 0; k < validValues.size(); ++k) {
					if (k == wrapAfter) {
						std::cout << "\n               ";
					} else if (k > 0) {
						std::cout << ", ";
					}
					std::cout << validValues[k];
					if (k + 1 == wrapAfter && k + 1 < validValues.size()) {
						std::cout << ",";
					}
				}
				std::cout << "\n";
				return;
			}

			if (isNumeric) {
				std::cout << "numeric value (min - max: " << entry->minValue
				          << " - " << entry->maxValue << ")\n";
				return;
			}

			std::cout << "Refer to description above\n";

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
		 * @brief Renders the single-setting edit screen including metadata, errors, and footer.
		 * @tparam ThemeT Resolved theme color struct type.
		 * @param key Configuration setting key.
		 * @param current Current setting value string.
		 * @param tc Active theme color palette.
		 * @param entry Metadata entry for the setting.
		 * @param validValues Enumerated valid values if applicable.
		 * @param isNumeric `true` if the setting is numeric.
		 * @param pos 1-based index within the active batch.
		 * @param total Total settings in the active batch.
		 * @param pendingErrors Error messages to display before clearing.
		 */
		template <typename ThemeT>
		void drawEditScreen(const std::string& key, const std::string& current,
		                    const ThemeT& tc, const ConfigEntry* entry,
		                    const std::vector<std::string>& validValues,
		                    bool isNumeric, std::size_t pos, std::size_t total,
		                    std::vector<std::string>& pendingErrors) {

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

			std::cout << tc.str << "Setting: " << tc.reset << tc.warning << key << tc.reset << "\n";
			std::cout << tc.str << "Current: " << tc.reset << currentColor << current << tc.reset << "\n";
			std::cout << "\nDescription: " << formatDescriptionComment(entry->comment) << tc.reset << "\n\n";

			drawValidValuesSection(key, tc, entry, validValues, isNumeric);
			drawBatchNavigationFooter(tc, pos, total);

		}

	} // namespace view

	/// High-level editor workflows for resetting defaults, batch editing, and input dispatch.
	namespace flow {

		/**
		 * @brief Checks whether a confirmation response represents an affirmative answer.
		 * @param answer Trimmed confirmation input.
		 * @return `true` for `"y"` or `"Y"`; `false` otherwise.
		 */
		bool isConfirmed(const std::string& answer) {

			return answer == "y" || answer == "Y";

		}

		/**
		 * @brief Restores all settings to defaults, reapplies effects, flushes disk, and reports status.
		 * @param screen Settings screen state updated with refreshed theme colors.
		 */
		void applyDefaultsAndReport(view::SettingsScreen& screen) {

			for (const auto& e : CONFIG_ORDERED_DEFAULTS) {
				ConfigCaches::g_configCache[e.key] = e.defaultValue;
			}
			applyConfigEffects(ConfigCaches::g_configCache);
			screen.tc = resolveOptionsTheme();

			bool saved = false;
			{
				SyncOutput sync;
				saved = flushCache(screen.configPath);
			}

			auto render = [&] { view::paintResetStatus(screen, saved); };
			pressEnterToContinueWithRepaint(render);

		}

		/**
		 * @brief Prompts to reset all settings to default values and executes reset if confirmed.
		 * @param screen Active settings screen state.
		 */
		void handleReset(view::SettingsScreen& screen) {

			reset_custom_keybindingsForSettingsEditor();
			std::string confirmPrompt("\n\001");
			confirmPrompt.append(color).append("\002Reset all settings to default? (y/n): \001")
			             .append(UI::Palette::BoldReset).append("\002");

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
		 * @param configPath Path to the configuration file.
		 * @param ordered Sorted 1-based setting indices to edit.
		 * @param inputErrors Tokenization errors from the initial selection line (shown on first pass).
		 */
		void runMultiEdit(const std::string& configPath,
		                  std::vector<int> ordered,
		                  const std::vector<std::string>& inputErrors) {

			const std::vector<std::string> noErrors;
			std::size_t i = 0;
			bool showErrors = true;
			bool done = false;

			while (!done) {
				const std::size_t n = ordered.size();
				const EditNav r = editSetting(configPath,
				                              CONFIG_ORDERED_DEFAULTS[ordered[i] - 1].key,
				                              showErrors ? inputErrors : noErrors,
				                              i + 1, n);
				showErrors = false;
				done = nav::advance(r, ordered, i);
			}

		}

		/**
		 * @brief Parses setting indices/ranges from @p input and launches batch editing.
		 * @param screen Active settings screen state.
		 * @param input Trimmed user selection string.
		 */
		void handleSelection(const view::SettingsScreen& screen, const std::string& input) {

			std::vector<std::string> slots(CONFIG_ORDERED_DEFAULTS.size());
			std::unordered_set<int> choices;

			tokenizeInput(input, slots, choices);

			const std::vector<std::string> inputErrors(
			    verboseSets.uniqueErrorTokenMessages.begin(),
			    verboseSets.uniqueErrorTokenMessages.end());

			if (choices.empty()) {
				if (!inputErrors.empty()) {
					view::reportNoValidInput(screen.tc);
				}
				return;
			}

			std::vector<int> ordered(choices.begin(), choices.end());
			std::sort(ordered.begin(), ordered.end());
			runMultiEdit(screen.configPath, std::move(ordered), inputErrors);

		}

		/**
		 * @brief Dispatches main-menu commands (`?`, `r`/`R`, or numeric selection tokens).
		 * @param screen Active settings screen state.
		 * @param input Trimmed input line from the main settings prompt.
		 */
		void handleMainInput(view::SettingsScreen& screen, const std::string& input) {

			if (input == "?") {
				helpSettingsEditor();
				return;
			}
			if (input == "r" || input == "R") {
				handleReset(screen);
				return;
			}
			handleSelection(screen, input);

		}

	} // namespace flow

} // namespace

// ============================================================================
// Public Entry Points
// ============================================================================

/**
 * @brief Runs the interactive prompt loop for a single configuration setting.
 * @param configPath Path to the configuration file on disk.
 * @param key Configuration key to edit.
 * @param inputErrors Initial error messages to surface on the first draw.
 * @param pos 1-based position of this setting in the current batch.
 * @param total Total number of settings in the current batch.
 * @return Navigation outcome (`Abort`, `Advance`, `Updated`, `Next`, `Prev`, or `GoTo`).
 */
EditNav editSetting(const std::string& configPath, const std::string& key,
                    const std::vector<std::string>& inputErrors,
                    std::size_t pos, std::size_t total) {

	auto tc = resolveOptionsTheme();
	const ConfigEntry* entry = findConfigEntry(key);
	if (!entry) {
		return EditNav::Advance;
	}

	const bool isNumeric = entry->numeric;
	std::vector<std::string> validValues = entry->values ? *entry->values : std::vector<std::string>{};

	term::NavBindGuard navGuard{total > 1};
	term::CompletionGuard completionGuard;
	term::CompleteModeGuard completeModeGuard;
	RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = 0;

	std::string current = settings_ops::resolveCurrent(key, entry);
	std::vector<std::string> pendingErrors = inputErrors;

	auto drawEdit = [&] {

		view::drawEditScreen(key, current, tc, entry, validValues, isNumeric, pos, total, pendingErrors);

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
		term::setupSettingLineEditor(total, isNumeric, validValues);

		SyncOutput promptFrame;
		drawEdit();
		std::cout << "\n";

		const std::string prompt = view::buildValuePrompt(tc);
		EditorLine rawInput = term::editLineWithRepaint(prompt, repaintEditOnResize);

		armPendingInputRestore();
		editorStartupHook = nullptr;

		if (!rawInput || (*rawInput)[0] == 27) {
			return EditNav::Abort;
		}

		const std::string newVal = trim(*rawInput);

		if (const auto navAction = nav::handleInput(*rawInput, pos, total, newVal); navAction.has_value()) {
			if (*navAction == EditNav::Next || *navAction == EditNav::Prev || *navAction == EditNav::GoTo) {
				return *navAction;
			}
			continue;
		}

		if (newVal.empty()) {
			return EditNav::Advance;
		}

		if (!settings_ops::validate(entry, newVal, tc, drawEdit)) {
			continue;
		}

		settings_ops::commitSetting(configPath, key, newVal, tc, current, drawEdit);
		return EditNav::Updated;
	}

}

/**
 * @brief Runs the interactive configuration editor.
 *
 * Displays settings grouped by section and lets the user edit entries by
 * index or restore all defaults.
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
 *   (@c EditNav::Updated) or skipped (@c EditNav::Advance) it is removed from
 *   the selection, so the "(n/total)" indicator, PgUp / PgDn navigation and
 *   "g#" numbering only cover the settings that have not been handled yet.
 *   After either result the loop continues with the setting that followed
 *   the removed one (wrapping to the first remaining one) and ends only when
 *   no setting is left. Settings reached only by navigation (PgUp / PgDn /
 *   g#) stay in the loop.
 * - **Input errors:** token errors from a multi-selection are passed to the
 *   first @c editSetting call and printed above its "Edit Setting" header.
 *   If the input produced only errors and no valid selection, the errors are
 *   listed followed by "No valid input provided", and the editor returns to
 *   the main prompt.
 * - **Persistence:** edits update the in-memory cache and runtime state, then
 *   attempt to write the configuration file. Resetting all settings follows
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

	struct SettingsGuard {
		~SettingsGuard() {

			reset_custom_keybindingsForSettingsEditor();

		}
	} guard;

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	syncCache(configPath);

	while (true) {
		verboseSets.uniqueErrorTokenMessages.clear();
		view::SettingsScreen screen{configPath, resolveOptionsTheme()};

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
			break;
		}

		flow::handleMainInput(screen, input);
	}

}
