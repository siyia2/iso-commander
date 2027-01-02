// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file editorGuards.cpp
 * @brief Checks native line editor guards, keybindings, hooks and terminal restoration.
 */

#include "../common/testHarness.h"
#include "../common/terminalSync.h"

import isocmd.frontend.util.editor.lineEditor;
import isocmd.backend.filter.engine;
import isocmd.frontend.tui.filter.livePreview;
import isocmd.backend.infra.refreshState;
import isocmd.backend.config.display;
import isocmd.frontend.util.editor.bindings.confirmation;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.util.editor.bindings.hotkeys;
import isocmd.frontend.util.editor.bindings.completion;
import isocmd.frontend.tui.input.editorGuards;
import isocmd.frontend.tui.search.prompts;
import isocmd.frontend.tui.selection.guards;
import isocmd.backend.config.settings;
import isocmd.frontend.tui.config.settingsEditor;
import isocmd.frontend.util.prompts.resize;
import isocmd.frontend.util.prompts.pause;
import isocmd.frontend.tui.write2usb.guards;
import isocmd.frontend.tui.ops.cpMvRm.prompt;
import isocmd.backend.ops.cpMvRm.engine;

namespace isocmd_tests {
	namespace {
		using namespace RetainAndRestoreLineEditorBuffer;
		using Binding = EditorCommand*;
		constexpr const char* up = "\033[A";
		constexpr const char* down = "\033[B";
		constexpr const char* pgUp = "\033[5~";
		constexpr const char* pgDown = "\033[6~";
		constexpr const char* esc = "\033";

		/**
		 * @brief Provide a recognizable key handler for restoration checks.
		 */
		int sentinelKey(int, int) { return 0; }

		/**
		 * @brief Provide a recognizable event callback for restoration checks.
		 */
		int sentinelHook() { return 0; }

		/**
		 * @brief Supply a test completion hook whose identity can be checked after unwinding.
		 */
		std::vector<std::string> sentinelCompletion(std::string_view, int, int) { return {}; }

		/**
		 * @brief Provide a stand-in completion display for editor state checks.
		 */
		void sentinelDisplay(std::vector<std::string>, int, int) {}

		/**
		 * @brief Provide a signal disposition that the test can identify after cleanup.
		 */
		void sentinelSignal(int) {}
		struct Unwind {};

		/**
		 * @brief Inspect the handler associated with an editor key sequence.
		 */
		Binding binding(const char* key) {
			return editorKeySequenceHandler(key);
		}

		/**
		 * @brief Inspect the binding for a single editor key.
		 */
		void key(const char* sequence, Binding expected) {
			CHECK(binding(sequence) == expected);
		}

		/**
		 * @brief Verify the navigation bindings used to recall history.
		 */
		void historyKeys() {
			key(pgUp, editorPreviousHistory);
			key(pgDown, editorNextHistory);
		}

		/**
		 * @brief Exercise normal and exceptional exits from the supplied guard scope.
		 */
		void allExitPaths(auto body, auto after) {
			for (int path = 0; path < 3; ++path) {
				try {
					body(path);
					CHECK(path != 2);
				} catch (const Unwind&) {
					CHECK(path == 2);
				}
				after();
			}
		}

		/**
		 * The actual guards are exercised on normal fallthrough, early return,
		 * and C++ exception unwinding (never throw through line editor C callbacks).
		 */
		/**
		 * @brief Leave the fixture through the selected exit path.
		 */
		void leave(int path) {
			if (path == 2) {
				throw Unwind{};
			}
		}

		/**
		 * @brief Check selection shortcuts and their original bindings after cleanup.
		 */
		void checkSelectionBindings(const std::array<Binding, 7>& commands) {
			key(pgUp, pgup_handler); key(pgDown, pgdn_handler);
			key(esc, exit_handler);
			const char* keys[] = {"*", "/", "P", "C", "R", "~", "?"};
			for (std::size_t i = 0; i < commands.size(); ++i) {
				key(keys[i], commands[i]);
			}
		}

		/**
		 * @brief Verify that selection shortcuts are installed and restored.
		 */
		void selectionBindings() {
			const char* keys[] = {"*", "/", "P", "C", "R", "~", "?"};
			const std::array<Binding, 7> commands{toggleFlno_handler, filter_handler,
				proc_handler, clr_handler, refresh_handler, toggleList_handler, help_handler};
			setup_custom_keybindingsForSelect();
			checkSelectionBindings(commands);
			reset_custom_keybindingsForSelect();
			allExitPaths([&](int exit) {
				for (auto k : keys) {
					key(k, editorInsertKey);
				}
				historyKeys(); key(esc, exit_handler);
				LineEditorKeybindingGuard guard;
				checkSelectionBindings(commands);
				reset_custom_keybindingsForCpMvWrite2Usb();
				for (auto k : {"*", "/", "P", "C", "R", "~"}) {
					key(k, editorInsertKey);
				}
				key("?", help_handler);
				guard.restore(); checkSelectionBindings(commands);
				reset_custom_keybindingsForRm();
				for (auto k : keys) {
					key(k, editorInsertKey);
				}
				guard.restore(); checkSelectionBindings(commands);
				g_editorPendingText = "selection input";
				if (exit == 1) {
					return;
				}
				leave(exit);
			}, [&] {
				for (auto k : keys) {
					key(k, editorInsertKey);
				}
				historyKeys(); key(esc, exit_handler);
				CHECK(g_editorPendingText.empty());
			});
			setup_custom_keybindingsForSettingsEditor();
			key("r", reset_handler);
			key("?", help_handler); key(esc, exit_handler);
			reset_custom_keybindingsForSettingsEditor();
			key("r", editorInsertKey); key("?", editorInsertKey); key(esc, exit_handler);
		}

		/**
		 * @brief Verify editor state around a folder search.
		 */
		void searchBindings() {
			for (int path = 0; path < 3; ++path) {
				editorCompletionHook = sentinelCompletion;
				key("?", editorInsertKey);
				auto run = [&] {
					SearchLineEditorGuard guard;
					setup_custom_keybindingsForSearches();
					editorCompletionHook = completeSpecialCommands;
					restoreLineEditorBuffer();
					historyKeys(); key("?", help_handler); key(esc, exit_handler);
					key("\t", completePrompt); key("\f", clearScreenAndBuffer);
					CHECK(editorCompletionHook == completeSpecialCommands);
					editorAddHistory("temporary search");
					if (path == 1) {
						return;
					}
					leave(path);
				};
				try { run(); CHECK(path != 2); } catch (const Unwind&) { CHECK(path == 2); }
				CHECK(editorCompletionHook == sentinelCompletion);
				key("\t", ignoreEditorKeybinding); key("\f", editorInsertKey);
				key("?", editorInsertKey); key(esc, exit_handler); historyKeys();
				CHECK(editorHistoryList().size() == 0);
			}
		}

		/**
		 * @brief Check key bindings used by file operation prompts.
		 */
		void operationBindings() {
			for (int path = 0; path < 3; ++path) {
				g_editorCompletionMode = 0;
				auto run = [&] {
					EditorKeyBindGuard keys;
					EditorCompletionModeGuard mode;
					EditorStartupHookGuard startup;
					restoreLineEditorBuffer();
					editorBindKeySequence("\033", sentinelKey);
					editorStartupHook = sentinelHook;
					g_editorCompletionMode = 1;
					key("\f", clearScreenAndBuffer); key("\t", completePrompt);
					key(esc, sentinelKey); CHECK(editorStartupHook == sentinelHook);
					if (path == 1) {
						return;
					}
					leave(path);
				};
				try { run(); CHECK(path != 2); } catch (const Unwind&) { CHECK(path == 2); }
				key("\t", ignoreEditorKeybinding); key("\f", ignoreEditorKeybinding);
				key(esc, exit_handler);
				CHECK(!editorStartupHook && g_editorCompletionMode == 0);
			}
			// Test form-feed independently: the other guard must not mask a failure.
			editorBindKey('\t', sentinelKey);
			allExitPaths([](int exit) {
				EditorFormFeedGuard guard;
				editorBindKey('\f', sentinelKey);
				key("\f", sentinelKey);
				if (exit == 1) {
					return;
				}
				leave(exit);
			}, [] { key("\f", ignoreEditorKeybinding); key("\t", sentinelKey); });
			g_editorCompletionMode = 1;
			{ EditorCompletionModeGuard outer; g_editorCompletionMode = 0;
				{ EditorCompletionModeGuard inner; g_editorCompletionMode = 1; }
				CHECK(g_editorCompletionMode == 0); }
			CHECK(g_editorCompletionMode == 1); g_editorCompletionMode = 0;
		}

		/**
		 * @brief Check the temporary navigation keys used by live filter preview.
		 */
		void previewBindings() {
			Binding previewUp = nullptr, previewDown = nullptr;
			EditorRedisplay* previewDisplay = nullptr;
			for (int path = 0; path < 3; ++path) {
				std::weak_ptr<RefreshState> owner;
				const auto pageSize = GlobalState::ITEMS_PER_PAGE;
				auto run = [&] {
					std::vector<std::string> files{"/sample/alpha.iso"};
					auto state = std::make_shared<RefreshState>();
					owner = state;
					FilterPreviewContext ctx;
					ctx.listType = "ISO_FILES"; ctx.listSubType = "cp";
					ctx.pendingIndices = &state->list.pendingIndices;
					ctx.hasPendingSelection = &state->list.hasPendingSelection;
					ctx.state = state;
					LivePreviewLineEditorGuard guard;
					configureLivePreview(ctx, files, false, false);
					if (!previewUp) {
						previewUp = binding(pgUp); previewDown = binding(pgDown);
						previewDisplay = editorRedisplayHook;
					}
					CHECK(previewUp != pgup_handler && previewUp != editorPreviousHistory);
					CHECK(previewDown != pgdn_handler && previewDown != editorNextHistory);
					CHECK(previewDisplay != editorRedisplay);
					key(pgUp, previewUp); key(pgDown, previewDown);
					CHECK(editorRedisplayHook == previewDisplay);
					resetLivePreviewIteration();
					CHECK(repaintLivePreviewOnResizeIfConfigured() && livePreviewWasRepainted());
					CHECK(GlobalState::ITEMS_PER_PAGE == pageSize && !activeFilter.has_value());
					if (path == 1) {
						return;
					}
					leave(path);
				};
				try { run(); CHECK(path != 2); } catch (const Unwind&) { CHECK(path == 2); }
				historyKeys(); CHECK(editorRedisplayHook == editorRedisplay);
				CHECK(owner.expired() && !livePreviewWasRepainted());
				CHECK(!repaintLivePreviewOnResizeIfConfigured());
			}
		}

		struct TerminalSnapshot {
			posix::termios tty{};
			posix::SignalAction interrupt{}, resize{};
			posix::sigset_t mask{};

			/**
			 * @brief Capture the terminal attributes and signal state for later comparison.
			 */
			TerminalSnapshot() {
				CHECK(posix::tcgetattr(posix::kSTDIN_FILENO, &tty) == 0);
				CHECK(posix::sigaction(posix::kSIGINT, nullptr, &interrupt) == 0);
				CHECK(posix::sigaction(posix::kSIGWINCH, nullptr, &resize) == 0);
				CHECK(posix::sigprocmask(posix::kSIG_SETMASK, nullptr, &mask) == 0);
			}
		};

		/**
		 * @brief Compare two signal masks by their membership.
		 */
		void sameMask(const posix::sigset_t& a, const posix::sigset_t& b) {
			for (int sig = 1; sig < posix::kNSIG; ++sig) {
				CHECK(posix::sigismember(&a, sig) == posix::sigismember(&b, sig));
			}
		}

		/**
		 * @brief Compare installed signal handlers, flags and masks.
		 */
		void sameAction(const posix::SignalAction& a, const posix::SignalAction& b) {
			CHECK(a.sa_flags == b.sa_flags);
			if (a.sa_flags & posix::kSA_SIGINFO) {
				CHECK(posix::signalAction(a) == posix::signalAction(b));
			} else {
				CHECK(posix::signalHandler(a) == posix::signalHandler(b));
			}
			sameMask(a.sa_mask, b.sa_mask);
		}

		/**
		 * @brief Compare the terminal attributes relevant to editor restoration.
		 */
		void sameTerminal(const TerminalSnapshot& before, const TerminalSnapshot& after) {
			const auto& a = before.tty; const auto& b = after.tty;
			CHECK(a.c_iflag == b.c_iflag && a.c_oflag == b.c_oflag);
			CHECK(a.c_cflag == b.c_cflag && a.c_lflag == b.c_lflag);
			CHECK(std::equal(std::begin(a.c_cc), std::end(a.c_cc), std::begin(b.c_cc)));
			CHECK(posix::cfgetispeed(&a) == posix::cfgetispeed(&b) && posix::cfgetospeed(&a) == posix::cfgetospeed(&b));
			sameAction(before.interrupt, after.interrupt); sameAction(before.resize, after.resize);
			sameMask(before.mask, after.mask);
		}

		/**
		 * @brief Verify USB mapping keys while the prompt owns the editor.
		 */
		void mappingKeys() {
			key("\t", completeMappingPrompt); key("\f", clearScreenAndBuffer);
			key(up, editorPreviousHistory); key(down, editorNextHistory); historyKeys();
			CHECK(editorCompletionHook == completeUsbMapping);
		}

		/**
		 * @brief Exercise installation and restoration of USB mapping bindings.
		 */
		void mappingBindings() {
			for (int path = 0; path < 3; ++path) {
				const TerminalSnapshot before;
				auto run = [&] {
					TerminalStateGuard mapping;
					mappingKeys();
					const auto display = editorCompletionDisplayHook;
					CHECK(display && display != displayCompletionMatches);
					allExitPaths([&](int exit) {
						ConfirmationModeGuard confirm;
						for (auto k : {"\t", "\f", up, down, pgUp, pgDown}) {
							key(k, ignoreEditorKeybinding);
						}
						CHECK(editorCompletionHook == completeUsbMapping);
						CHECK(editorCompletionDisplayHook == display);
						if (exit == 1) {
							return;
						}
						leave(exit);
					}, [&] { mappingKeys(); CHECK(editorCompletionDisplayHook == display); });
					if (path == 1) {
						return;
					}
					leave(path);
				};
				try { run(); CHECK(path != 2); } catch (const Unwind&) { CHECK(path == 2); }
				CHECK(!editorCompletionHook);
				CHECK(editorCompletionDisplayHook == displayCompletionMatches);
				key("\t", ignoreEditorKeybinding); key("\f", ignoreEditorKeybinding);
				key(up, editorPreviousHistory); key(down, editorNextHistory); historyKeys();
				// The USB guard deliberately leaves SIGINT ignored and VEOF disabled.
				// Assert this documented policy, then restore the PTY test baseline.
				const TerminalSnapshot after;
				CHECK(posix::signalHandler(after.interrupt) == posix::ignoreSignal() && after.tty.c_cc[posix::kVEOF] == posix::k_POSIX_VDISABLE);
				CHECK(posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSANOW, &before.tty) == 0);
				CHECK(posix::sigaction(posix::kSIGINT, &before.interrupt, nullptr) == 0);
				sameTerminal(before, TerminalSnapshot{});
			}
		}

		/**
		 * @brief Verify cleanup when a resize watcher leaves scope unexpectedly.
		 */
		void watcherUnwinding() {
			editorEventHook = sentinelHook;
			const auto oldResizeHook = editorResizeHook;
			const int oldWakeFd = editorResizeWakeFd;
			const auto sentinelResize = +[] {};
			editorResizeHook = sentinelResize;
			const TerminalSnapshot before;
			for (int path = 0; path < 3; ++path) {
				auto run = [&] {
					ListResizeWatcher watcher([] {});
					CHECK(editorEventHook == sentinelHook);
					CHECK(editorResizeHook != sentinelResize && editorResizeHook != nullptr);
					CHECK(editorResizeWakeFd >= 0);
					CHECK(TerminalSnapshot{}.resize.sa_flags & posix::kSA_SIGINFO);
					if (path == 1) {
						return;
					}
					leave(path);
				};
				try { run(); CHECK(path != 2); } catch (const Unwind&) { CHECK(path == 2); }
				CHECK(editorEventHook == sentinelHook && editorResizeHook == sentinelResize);
				CHECK(editorResizeWakeFd == oldWakeFd);
				sameTerminal(before, TerminalSnapshot{});
			}
			editorResizeHook = oldResizeHook;
		}

		/** @brief Exercise buffer boundaries without altering the pending prompt input. */
		void checkBufferApis() {
			// Exercise public buffer APIs inside a real, instrumented PTY session.
			editorInsertText("abcdef");
			CHECK(editorCopyText(-10, 99) == "abcdef");
			CHECK(editorCopyText(4, 2).empty());
			CHECK(editorCopyText(99, 100).empty());
			editorInsertKey(0, 'x');
			editorInsertKey(2, 0);
			editorInsertKey(2, 256);
			CHECK(editorCopyText(0, 99) == "abcdef");
			editorInsertKey(2, 'x');
			CHECK(editorCopyText(0, 99) == "abcdefxx");
			editorReplaceLine("ab");
			CHECK(editorCursor == 2 && editorBufferEnd == 2);
			editorPreviousHistory(0, 0);
			editorNextHistory(-1, 0);
			CHECK(editorCopyText(0, 99) == "ab");
			editorReplaceLine("");
			CHECK(editorCursor == 0 && editorBufferEnd == 0);
		}

		/** @brief Keep the cursor at the completed token across a prompt restart. */
		void completionCursorRestore() {
			TempDir temp;
			std::filesystem::create_directory(temp.path / "UniqueDirectory");
			const auto prefix = (temp.path / "UniqueD").string();
			const auto completed = (temp.path / "UniqueDirectory").string() + "/";
			EditorStartupHookGuard startup;
			EditorCompletionModeGuard mode;
			EditorKeyBindGuard keys;
			PendingLineEditorTextClearGuard pending;
			g_editorPendingText = prefix + ";/other/path/";
			g_editorCompletionMode = 1;
			prepareCompletionInputRestore();
			editLine("", [] {
				editorCursor = static_cast<int>(editorCopyText(0, editorBufferEnd).find(';'));
				completePrompt(0, 0);
				CHECK(editorDone == 1);
			});
			CHECK(g_editorPendingText == completed + ";/other/path/");
			prepareCompletionInputRestore();
			const auto result = editLine("", [] {
				CHECK(editorCursor == static_cast<int>(editorCopyText(0, editorBufferEnd).find(';')));
				CHECK(g_editorPendingText.empty());
				editorDone = 1;
			});
			CHECK(result && *result == completed + ";/other/path/");
		}

		bool cancellationStateObserved = false;

		/**
		 * @brief Observe the cancellation state during a terminal test.
		 */
		int observeCancellation() {
			checkBufferApis();
			cancellationStateObserved = editorCompletionHook == nullptr &&
				editorCatchSigwinch == 0 && editorEventHook == sentinelHook && editorResizeHook != nullptr &&
				editorRedisplayHook != editorRedisplay &&
				editorKeySequenceHandler("\t") != sentinelKey;
			return 0;
		}

		/**
		 * @brief Exercise cancellation during a prompt and check terminal recovery.
		 */
		void cancellationPrompt(bool eof) {
			editorBindKey('\t', sentinelKey);
			editorCompletionHook = sentinelCompletion;
			editorCompletionDisplayHook = sentinelDisplay;
			editorEventHook = sentinelHook;
			editorStartupHook = observeCancellation;
			cancellationStateObserved = false;
			editorRedisplayHook = editorRedisplay;
			const auto catchWinch = editorCatchSigwinch;
			const auto oldResizeHook = editorResizeHook;
			const int oldWakeFd = editorResizeWakeFd;
			const TerminalSnapshot before;
			auto line = editLineWithResize(eof ? "RAII-EOF> " : "RAII-ESC> ", [] {}, true);
			if (eof) {
				CHECK(!line);
			} else {
				CHECK(line && std::string_view(*line) == "\033");
			}
			key("\t", sentinelKey);
			CHECK(editorCompletionHook == sentinelCompletion);
			CHECK(cancellationStateObserved);
			CHECK(editorCompletionDisplayHook == sentinelDisplay && editorStartupHook == observeCancellation);
			CHECK(editorEventHook == sentinelHook && editorRedisplayHook == editorRedisplay);
			CHECK(editorCatchSigwinch == catchWinch && editorResizeHook == oldResizeHook);
			CHECK(editorResizeWakeFd == oldWakeFd);
			sameTerminal(before, TerminalSnapshot{});
			editorStartupHook = nullptr;
		}

		/**
		 * @brief Exercise repainting after a resize delivered to a worker.
		 */
		void workerResizePrompt() {
			const TerminalSnapshot before;
			bool initial = true;
			terminal_sync::deliverWorkerResizeOnNextPause();
			pressEnterToReturnWithRepaint([&] {
				std::cout << (std::exchange(initial, false) ? "RAII-WORKER-INITIAL" : "RAII-WORKER-REPAINT") << std::flush;
			});
			sameTerminal(before, TerminalSnapshot{});
		}

		int settingsStage = 0;
		Binding numericTab = nullptr;
		std::string settingsFailure;

		unsigned long lastSettingsSession = 0;

		/**
		 * @brief Check value completion and navigation in the settings prompt.
		 */
		void checkSettingsValue() {
			key("\f", dismissCompletionListAndClearScreen);
			key(pgUp, pgup_handler); key(pgDown, pgdn_handler);
			CHECK(g_editorCompletionMode == 0);
			if (settingsStage == 2) {
				CHECK(editorCompletionHook == completeSettingValue);
				key("\t", completePrompt);
			} else {
				CHECK(!editorCompletionHook);
				numericTab = binding("\t");
				CHECK(numericTab && numericTab != completePrompt && numericTab != editorComplete);
			}
		}

		/**
		 * @brief Inspect the editor hooks while the settings list is active.
		 */
		void checkSettingsMenu() {
			CHECK(!g_activeSettingValues && !editorCompletionHook);
			CHECK(g_editorCompletionMode == 1);
			historyKeys(); key("\f", ignoreEditorKeybinding);
			key("?", settingsStage == 6 ? editorInsertKey : help_handler);
			key("r", settingsStage == 6 ? editorInsertKey : reset_handler);
			if (numericTab) {
				key("\t", numericTab);
			}
		}

		/**
		 * @brief Inspect editor state while the settings prompt is active.
		 */
		int observeSettings() {
			const auto session = terminal_sync::lineEditorSession();
			if (session == lastSettingsSession) {
				return 0;
			}
			lastSettingsSession = session;
			try {
				CHECK(settingsStage < 8);
				CHECK(editorCompletionDisplayHook == displayCompletionMatches);
				CHECK(!editorStartupHook && SettingsEditorRepaint::get());
				key(esc, exit_handler);
				if (settingsStage == 2 || settingsStage == 3) {
					CHECK((g_activeSettingValues != nullptr) == (settingsStage == 2));
					checkSettingsValue();
				} else {
					checkSettingsMenu();
				}
			} catch (const std::exception& e) {
				if (settingsFailure.empty()) {
					settingsFailure = e.what();
				}
			}
			std::cout << "RAII-SETTINGS-" << settingsStage++ << "-READY\n" << std::flush;
			return 0;
		}

		/**
		 * @brief Check the temporary editor bindings used by settings screens.
		 */
		void settingsBindings() {
			TempDir temp;
			const auto config = temp.path / "config";
			writeFile(config, "pagination = 2\nfilenames_only = off\n");
			restoreLineEditor();
			g_editorCompletionMode = 1;
			lastSettingsSession = terminal_sync::lineEditorSession();
			editorEventHook = observeSettings;
			interactiveConfigEditor(config.string());
			if (!settingsFailure.empty()) {
				throw std::runtime_error(settingsFailure);
			}
			CHECK(settingsStage == 8);
			CHECK(!g_activeSettingValues && !editorCompletionHook);
			CHECK(editorCompletionDisplayHook == displayCompletionMatches);
			CHECK(!editorStartupHook && g_editorPendingText.empty() && g_editorCompletionMode == 1);
			CHECK(!SettingsEditorRepaint::get());
			key("r", editorInsertKey); key("?", editorInsertKey); key(esc, exit_handler);
			historyKeys(); key("\t", numericTab); key("\f", ignoreEditorKeybinding);
			CHECK(editorEventHook == observeSettings);
			g_editorCompletionMode = 0;
			editorEventHook = nullptr;
		}
		/**
		 * @brief Verify that staged selection text cannot prefill file operation prompts.
		 */
		void operationInputIsolation() {
			const std::vector<std::string> files{"/tmp/selection.iso"};
			const std::vector<std::vector<int>> chunks{{1}};
			for (auto operation : {FileOperation::Copy, FileOperation::Move, FileOperation::Remove}) {
				FileOperationOptions options{files, {}, operation};
				bool resetFilter = false, filterHistory = false;
				g_editorPendingText = "asd";
				editorEventHook = [] {
					CHECK(editorCopyText(0, editorBufferEnd).empty());
					return exit_handler(1, 27);
				};
				CHECK(!promptForFileOperation(options, chunks, resetFilter, filterHistory));
				CHECK(g_editorPendingText.empty());
				editorEventHook = nullptr;
			}
		}
	} // namespace

	/**
	 * @brief Exercises editor guards and terminal restoration in an isolated PTY child.
	 */
	int lineEditorGuardsChild() {
		try {
			editorClearHistory();
			CHECK(editorCopyText(0, 10).empty());
			editorInsertText("outside session");
			editorReplaceLine("outside session");
			CHECK(editorPreviousHistory(1, 0) == 0);
			CHECK(editorNextHistory(1, 0) == 0);
			CHECK(editorQueryCursorRow() == 0);
			editorDiscardPendingInput();
			CHECK(editorTakePendingInput() == -1);
			enable_ctrl_d();
			posix::SignalAction action{};
			posix::signalHandler(action) = sentinelSignal;
			action.sa_flags = posix::kSA_RESTART;
			posix::sigemptyset(&action.sa_mask); posix::sigaddset(&action.sa_mask, posix::kSIGUSR1);
			CHECK(posix::sigaction(posix::kSIGWINCH, &action, nullptr) == 0);
			CHECK(posix::sigaction(posix::kSIGINT, &action, nullptr) == 0);
			posix::sigset_t blocked{};
			posix::sigemptyset(&blocked); posix::sigaddset(&blocked, posix::kSIGUSR2);
			CHECK(posix::sigprocmask(posix::kSIG_BLOCK, &blocked, nullptr) == 0);
			selectionBindings(); searchBindings(); operationBindings(); previewBindings();
			mappingBindings(); watcherUnwinding();
			cancellationPrompt(false); cancellationPrompt(true);
			const TerminalSnapshot before;
			try {
				pressEnterToReturnWithRepaint([] { throw Unwind{}; });
				CHECK(false);
			} catch (const Unwind&) { sameTerminal(before, TerminalSnapshot{}); }
			pressEnterToReturnWithRepaint([] { std::cout << "RAII-PAUSE" << std::flush; });
			sameTerminal(before, TerminalSnapshot{});
			workerResizePrompt();
			std::cout << "RAII-TRANSCRIPT\n[✗] mount: privileged operation failed\n";
			pressEnterToReturnPreservingOutput();
			sameTerminal(before, TerminalSnapshot{});
			settingsBindings();
			operationInputIsolation();
			completionCursorRestore();
			std::cout << "RAII-GUARDS-PASS\n" << std::flush;
			return 0;
		} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
	}
} // namespace isocmd_tests
