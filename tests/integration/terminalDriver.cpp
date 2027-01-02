// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"

import isocmd.frontend.util.terminal.textWidth;

#include "terminalSession.h"

namespace isocmd_tests {
	using namespace terminal_detail;

	/** @brief Verify failure previews and byte-exact persistent captures. */
	void terminalDiagnosticReporting() {
		const std::string raw = "\033[31mred\033[0m\r\nred\n\033]title\033\\last\n";
		CHECK(terminal_diagnostics::preview(raw) == "red\nlast\n");
		std::string many;
		for (int i = 0; i < 40; ++i) {
			many += std::to_string(i) + '\n';
		}
		CHECK(terminal_diagnostics::preview(many).starts_with("[earlier lines omitted]\n10\n"));
		CHECK(terminal_diagnostics::preview(std::string(500, 'x')).size() == 244);
		const auto path = terminal_diagnostics::saveCapture(raw);
		CHECK(!path.empty());
		const auto captured = readFile(path);
		fs::remove(path);
		CHECK(captured == raw);
	}


	namespace {
		/**
		 * Input redisplay may use carriage returns and horizontal cursor moves,
		 * but must not advance vertically or print an entire multi-screen paste.
		 */
		/**
		 * @brief Verify that horizontal scrolling keeps the input on one terminal row.
		 */
		void checkSingleRowInput(std::string_view output, std::string_view label) {
			CHECK(has(plain(output), label)); // The fixed label survives scrolling.
			CHECK(!has(output, "\n"));
			CHECK(!has(output, "\033[A") && !has(output, "\033[B"));
			CHECK(!has(plain(output), std::string(2400, 'b')));
		}

		/**
		 * Check that the gap is exactly one visible, non-space cell, not a
		 * particular Unicode overflow glyph.
		 */
		/**
		 * @brief Check the spacing left beside an input overflow marker.
		 */
		void checkOverflowGap(std::string_view row, std::string_view label, std::string_view tail) {
			CHECK(row.starts_with(label) && row.ends_with(tail));
			CHECK(row.size() >= label.size() + tail.size());
			const auto gap = row.substr(label.size(), row.size() - label.size() - tail.size());
			CHECK(visibleWidth(std::string(gap)) == 1 && gap != " ");
		}

		/**
		 * @brief Check scrolling and cursor movement with an overlong input line.
		 */
		void checkLongInput(TerminalSession& term, std::size_t start) {
			const auto prompt = waitForNewInput(term, start);
			const auto label = inputRow(term, prompt);
			CHECK(!label.empty());
			term.send("START-OF-INPUT" + std::string(160, 'a') + "TYPED-END!");
			const auto typed = waitForInputRow(term, term.waitFor("!", prompt));
			checkSingleRowInput(std::string_view(term.output).substr(prompt, typed - prompt), label);
			CHECK(inputRow(term, typed).starts_with(label));
			term.send("\033[200~" + std::string(2400, 'b') + "PASTE-END@\nmultiline\nPASTE-FINAL#\033[201~");
			const auto pasted = waitForInputRow(term, term.waitFor("#", typed));
			checkSingleRowInput(std::string_view(term.output).substr(typed, pasted - typed), label);
			CHECK(inputRow(term, pasted).starts_with(label));
			// Resize with the cursor at the far end of the line, then edit its
			// hidden beginning and submit the entire, untruncated buffer.
			term.resize(18, 40);
			const auto repaint = term.waitFor("LONG-REPAINT", pasted);
			const auto restored = waitForInputRow(term, term.waitFor("#", repaint));
			term.resize(32, 120);
			const auto wider = term.waitFor("LONG-REPAINT", restored);
			const auto widened = waitForInputRow(term, term.waitFor("#", wider));
			term.send("\033[H");
			const auto beginning = term.waitFor("START-OF-INPUT", widened);
			const auto right = waitForInputRow(term, beginning);
			const auto row = inputRow(term, right);
			CHECK(row.starts_with(label + "START-OF-INPUT"));
			CHECK(!row.ends_with("PASTE-FINAL#") && !row.ends_with("a") && !row.ends_with("b"));
			CHECK(visibleWidth(row) <= 119);
			term.send("X\033[F\n");
			term.waitFor("TEST-LONG-INPUT-PASS", right);
		}

		/**
		 * @brief Verify the display of spaces at the scrolling boundary.
		 */
		void checkOverflowSpace(TerminalSession& term, std::size_t start) {
			// The fixture has a fixed-width label. The viewport starts at a space.
			const auto prompt = waitForNewInput(term, start);
			const auto label = inputRow(term, prompt);
			term.send("\033[200~" + std::string(160, 'a') + " " + std::string(84, 'b') + "\033[201~");
			const auto tail = waitForInputRow(term, term.waitFor(std::string(84, 'b'), prompt));
			checkOverflowGap(inputRow(term, tail), label, std::string(84, 'b'));
			term.send("\033[HX\033[F\n");
			term.waitFor("TEST-OVERFLOW-SPACE-PASS", tail);
		}

		/**
		 * @brief Verify that clipping the prompt label does not change the input style.
		 */
		void checkClippedPromptColor(TerminalSession& term, std::size_t start) {
			const std::string labelStyle = "\033[32m", inputStyle = "\033[1;35m";
			const auto prompt = waitForNewInput(term, start);
			// At 20 columns only 15 label cells fit, and none of its trailing text.
			term.resize(24, 20);
			term.send("xy");
			const auto narrow = waitForInputRow(term, term.waitFor("xy", prompt));
			CHECK(rawInputRow(term.output, narrow) == labelStyle + std::string(15, 'p') + inputStyle + "xy");
			// The complete label returns with the same input style after widening.
			term.resize(32, 120);
			term.send("z");
			const auto wide = waitForInputRow(term, term.waitFor("xyz", narrow));
			CHECK(rawInputRow(term.output, wide) == labelStyle + std::string(40, 'p') + "> " + inputStyle + "xyz");
			term.send("\n");
			term.waitFor("TEST-CLIPPED-PROMPT-PASS", wide);
		}
	} // namespace
	/**
	 * @brief Drive the pseudo-terminal scenario for input rendering and resizing.
	 */
	int terminalTest(const char* binary) {
		try {
			TerminalSession terminal(binary);
			try {
				const auto initial = waitForNewInput(terminal);
				terminal.send("abc");
				waitForInputRow(terminal, terminal.waitFor("abc", initial));
				for (const auto& [rows, cols] : {std::pair{18, 45}, std::pair{32, 100}, std::pair{12, 30}, std::pair{24, 80}}) {
					const auto start = terminal.output.size();
					terminal.resize(rows, cols);
					const auto repainted = terminal.waitFor("TEST-REPAINT", start);
					waitForInputRow(terminal, terminal.waitFor("abc", repainted));
				}
				// A burst may coalesce intermediate sizes, but the final dimensions
				// must be repainted without waiting for another keystroke.
				const auto burstStart = terminal.output.size();
				for (unsigned short cols = 55; cols <= 95; cols += 5) {
					terminal.resize(27, cols);
				}
				const auto finalResize = terminal.waitFor("TEST-REPAINT 27 95", burstStart);
				waitForInputRow(terminal, terminal.waitFor("abc", finalResize));
				// Move the editing cursor before another character is inserted.
				terminal.send("\033[DX\033[C" "def\n");
				const auto passed = terminal.waitFor("TEST-TERMINAL-PASS");
				checkLongInput(terminal, passed);
				checkOverflowSpace(terminal, terminal.waitFor("TEST-LONG-INPUT-PASS", passed));
				checkClippedPromptColor(terminal, terminal.waitFor("TEST-OVERFLOW-SPACE-PASS", passed));
				const auto unicode = terminal.waitFor("UNICODE ↵ Ω> ", terminal.waitFor("TEST-CLIPPED-PROMPT-PASS", passed));
				terminal.send("é界");
				const auto typed = waitForInputRow(terminal, terminal.waitFor("é界", unicode));
				CHECK(inputRow(terminal, typed) == "UNICODE ↵ Ω> é界");
				terminal.send("\n");
				terminal.waitFor("TEST-UNICODE-PASS", typed);
				terminal.waitForExit();
			} catch (...) {
				printOutput(terminal.output);
				throw;
			}
			std::cout << "PASS: PTY input, resize and editor restoration\n";
			return 0;
		} catch (const std::exception& e) {
			std::cerr << isocmd_tests::failureReport("PTY resize", terminal_diagnostics::preview(e.what()));
			return 1;
		}
	}

	/**
	 * @brief Drive the pseudo-terminal scenario for editor hook and terminal restoration.
	 */
	int lineEditorGuardsTest(const char* binary) {
		try {
			TerminalSession terminal(binary, "--editor-guards-child");
			try {
				waitForNewInput(terminal);
				terminal.send("\x1b");
				const auto eof = waitForNewInput(terminal, terminal.output.size());
				terminal.send("\x04");
				const auto pause = terminal.waitFor(terminal_sync::pause, terminal.waitFor("RAII-PAUSE", eof));
				terminal.resize(21, 70);
				terminal.waitFor(terminal_sync::pause, terminal.waitFor("RAII-PAUSE", pause));
				terminal.send("\x1b");
				const auto workerRepaint = terminal.waitFor("RAII-WORKER-REPAINT", pause);
				terminal.waitFor(terminal_sync::pause, workerRepaint);
				terminal.send("\x1b");
				const auto transcript = terminal.waitFor("RAII-TRANSCRIPT", workerRepaint);
				const auto failure = terminal.waitFor("privileged operation failed", transcript);
				const auto ready = terminal.waitFor(terminal_sync::pause, terminal.waitFor("to return...", failure));
				terminal.resize(18, 54);
				const auto resized = terminal.waitFor(terminal_sync::pause, ready);
				terminal.resize(21, 70);
				const auto restored = terminal.waitFor(terminal_sync::pause, resized);
				const auto frame = std::string_view(terminal.output).substr(ready, restored - ready);
				CHECK(!frame.contains("\033[2J") && !frame.contains("\033[3J"));
				CHECK(!frame.contains("to return...") && !frame.contains("privileged operation failed"));
				terminal.send("\n");
				// Open all categories, then exercise enum and numeric settings in one batch.
				const char* inputs[] = {"1-6\n", "10 23\n", "\x1b[6~", "\x1b", "\x1b", "r", "n\n", "\x1b"};
				for (std::size_t stage = 0; stage < std::size(inputs); ++stage) {
					terminal.waitFor("RAII-SETTINGS-" + std::to_string(stage) + "-READY");
					terminal.send(inputs[stage]);
				}
				terminal.waitFor("RAII-GUARDS-PASS");
				terminal.waitForExit();
			} catch (...) { printOutput(terminal.output); throw; }
			std::cout << "PASS: RAII keybindings, hooks, completion and terminal restoration\n";
			return 0;
		} catch (const std::exception& e) {
			std::cerr << isocmd_tests::failureReport("RAII restoration", terminal_diagnostics::preview(e.what())); return 1;
		}
	}

	/**
	 * Drive the real application entry point, linked with a sandbox-only lock.
	 */
	/**
	 * @brief Drive the pseudo-terminal scenario for menu navigation.
	 */
	int menuTest(const char* binary) {
		try {
			TerminalSession terminal(binary, nullptr);
			try {
				auto menu = [&](std::string_view title, std::size_t start) {
					const auto end = waitForAtomicPrompt(terminal, start);
					CHECK(has(listFrame(terminal, start, end), title));
					return end;
				};
				auto start = menu("Main Menu", 0);
				const char* sandbox = std::getenv("ISOCMD_TEST_SANDBOX");
				CHECK(sandbox);
				const auto lockPath = fs::path(sandbox) / "isocmd.lock";
				ReadFd instance(lockPath);
				posix::Stat before{};
				CHECK(posix::fstat(instance.fd, &before) == 0);
				CHECK(posix::flock(instance.fd, posix::kLOCK_EX | posix::kLOCK_NB) == -1);
				CHECK(posix::error() == posix::kEWOULDBLOCK);
				// Queue blank submissions together: every new menu must include its prompt.
				terminal.send("\n\n\n\n");
				for (int i = 0; i < 4; ++i) {
					start = menu("Main Menu", start);
				}
				terminal.send("invalid");
				waitForInputRow(terminal, terminal.waitFor("invalid", start));
				start = terminal.output.size(); terminal.resize(18, 55);
				auto end = waitForRepaintedInput(terminal, start);
				CHECK(has(listFrame(terminal, start, end), "Main Menu"));
				CHECK(inputRow(terminal, end).ends_with("invalid"));
				start = terminal.output.size(); terminal.send("\n");
				menu("Main Menu", start);
				start = terminal.output.size(); terminal.send("1\n");
				menu("ManageISO", start);
				start = terminal.output.size(); terminal.send("\x1b");
				menu("Main Menu", start);
				start = terminal.output.size(); terminal.send("2\n");
				menu("Convert2ISO", start);
				start = terminal.output.size(); terminal.send("1\n");
				end = waitForNewInput(terminal, start);
				// The search prompt has a multiline header; its copy is not a contract.
				const auto header = terminal.output.rfind(terminal_sync::input, end);
				CHECK(header != std::string::npos && header >= start);
				CHECK(has(plain(std::string_view(terminal.output).substr(header, end-header)), "\n"));
				start = terminal.output.size(); terminal.send("\x1b");
				menu("Convert2ISO", start);
				start = terminal.output.size(); terminal.send("5\n");
				end = waitForNewInput(terminal, start);
				const auto uifHeader = terminal.output.rfind(terminal_sync::input, end);
				CHECK(uifHeader != std::string::npos && uifHeader >= start);
				CHECK(has(plain(std::string_view(terminal.output).substr(uifHeader, end-uifHeader)), ".uif"));
				start = terminal.output.size(); terminal.send("\x1b");
				menu("Convert2ISO", start);
				for (const auto& [choice, extension] : std::array<std::pair<std::string_view, std::string_view>, 3>{{{"6\n", ".b5i"}, {"7\n", ".cdi"}, {"8\n", ".pdi"}}}) {
					start = terminal.output.size(); terminal.send(std::string(choice));
					end = waitForNewInput(terminal, start);
					const auto legacyHeader = terminal.output.rfind(terminal_sync::input, end);
					CHECK(legacyHeader != std::string::npos && legacyHeader >= start);
					CHECK(has(plain(std::string_view(terminal.output).substr(legacyHeader, end-legacyHeader)), std::string(extension)));
					start = terminal.output.size(); terminal.send("\x1b");
					menu("Convert2ISO", start);
				}
				start = terminal.output.size(); terminal.send("\x04");
				menu("Main Menu", start);
				start = terminal.output.size(); terminal.send("3\n");
				waitForNewInput(terminal, start);
				start = terminal.output.size(); terminal.send("\x1b");
				menu("Main Menu", start);
				start = terminal.output.size(); terminal.send("4\n");
				end = waitForNewInput(terminal, start);
				CHECK(has(listFrame(terminal, start, end), "Settings Editor"));
				start = terminal.output.size(); terminal.send("\x1b");
				menu("Main Menu", start);
				terminal.send("5\n"); terminal.waitForExit();
				posix::Stat after{};
				CHECK(posix::stat(lockPath.c_str(), &after) == 0);
				CHECK(before.st_dev == after.st_dev && before.st_ino == after.st_ino);
				CHECK(posix::flock(instance.fd, posix::kLOCK_EX | posix::kLOCK_NB) == 0);
			} catch (...) { printOutput(terminal.output); throw; }
			std::cout << "PASS: interactive main menu, submenus, settings, import and resize\n";
			return 0;
		} catch (const std::exception& e) {
			std::cerr << isocmd_tests::failureReport("interactive navigation", terminal_diagnostics::preview(e.what())); return 1;
		}
	}
} // namespace isocmd_tests
