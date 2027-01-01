// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"

import isocmd.frontend.util.terminal.textWidth;

#include "terminalSession.h"

namespace isocmd_tests {
	using namespace terminal_detail;

	/** @brief Check both the configured cap and its effective runtime pool size. */
	static void checkThreadCap(std::string_view frame, unsigned cap) {
		const auto size = std::min(cap, std::max(2u, std::thread::hardware_concurrency()));
		CHECK(has(frame, "Setting: Threads / pool\nCurrent: " + std::to_string(cap) +
			"\nSize:    " + std::to_string(size) + "\n"));
	}

	/** @brief Unreadable settings must not imply a known or editable database limit. */
	static void checkUnavailableLimit(const char* binary, const fs::path& config) {
		const auto original = readFile(config);
		const auto db = workflowHome()/".local/share/isocmd/database/iso_commander_database.txt";
		fs::create_directories(db.parent_path());
		writeFile(db, "");
		fs::permissions(config, fs::perms::none);
		runMenuWorkflow(binary, [&](TerminalSession& term) {
			step(term, "4\n", selectionPrompt);
			step(term, "1\n", selectionPrompt);
			expectStep(term, "2\n", valuePrompt, "Current: N/A");
			const auto edit = step(term, "4\n", continuePrompt);
			CHECK(has(edit, "Database limit not applied."));
			CHECK(!has(edit, "memory-only"));
			step(term, "\n", selectionPrompt);
			step(term, "r", inputPrompt);
			expectStep(term, "y\n", continuePrompt, "Database limit not applied.");
			step(term, "\n", selectionPrompt);
			step(term, "\x1b", selectionPrompt);
			step(term, "\x1b", mainPrompt);
			step(term, "3\n", inputPrompt);
			expectStep(term, "*stats\n", returnPrompt, "0 B / (N/A)");
			step(term, "\n", inputPrompt);
			writeFile(db, "/one.iso\n");
			expectStep(term, "*stats\n", returnPrompt, "9 B / (N/A)");
			step(term, "\n", inputPrompt);
			step(term, "\x1b", mainPrompt);
		});
		fs::permissions(config, fs::perms::owner_all);
		CHECK_EQ(readFile(config), original);
	}

	/**
	 * @brief Drive the pseudo-terminal scenario for settings validation and persistence.
	 */
	int settingsWorkflowTest(const char* binary) {
		try {
			const auto home = workflowHome();
			const auto config = home/".config/isocmd/config";
			fs::create_directories(config.parent_path());
			writeFile(config, "pagination = 2\nauto_import = off\nfilenames_only = off\n");
			runMenuWorkflow(binary, [&](TerminalSession& term) {
				const auto frame = step(term, "4\n", selectionPrompt);
				CHECK(has(frame, "Settings Editor"));
				CHECK(has(frame, "Write2USB"));
				CHECK(!has(frame, "combined_thread_cap"));
				const auto original = readFile(config);
				const auto overviewHelp = step(term, "?", returnPrompt);
				CHECK(has(overviewHelp, "Selecting Categories (↵)"));
				CHECK(!has(overviewHelp, "Selecting Settings (↵)"));
				CHECK(has(overviewHelp, "Select multiple categories to display their settings together"));
				CHECK(!has(overviewHelp, "Select multiple settings to edit them in sequence"));
				step(term, "\n", selectionPrompt);
				const auto mixed = step(term, "10 2\n", selectionPrompt);
				CHECK(has(mixed, "Invalid index: '10'"));
				CHECK(has(mixed, "--- Appearance ---"));
				step(term, "\x1b", selectionPrompt);
				expectStep(term, "10\n", pausePrompt, "No valid input provided");
				step(term, "\n", selectionPrompt);
				expectStep(term, "2\n", selectionPrompt, "--- Appearance ---");
				step(term, "\x1b", selectionPrompt);
				// Combined categories retain display order and continuous setting indices.
				const auto combined = step(term, "5 1 1\n", selectionPrompt);
				CHECK(has(combined, "--- Database ---"));
				CHECK(has(combined, "--- Write2USB ---"));
				CHECK(!has(combined, "--- Appearance ---"));
				const auto categoryHelp = step(term, "?", returnPrompt);
				CHECK(has(categoryHelp, "Selecting Settings (↵)"));
				CHECK(!has(categoryHelp, "Selecting Categories (↵)"));
				CHECK(has(categoryHelp, "Select multiple settings to edit them in sequence"));
				CHECK(!has(categoryHelp, "Select multiple categories to display their settings together"));
				step(term, "\n", selectionPrompt);
				expectStep(term, "3\n", valuePrompt, "Setting: checksum_verification");
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				const auto separated = step(term, "3-1 1\n", selectionPrompt);
				CHECK(has(separated, "--- Display ---"));
				CHECK(!has(separated, "--- Write2USB ---"));
				expectStep(term, "6\n", valuePrompt, "Setting: filenames_only");
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				// Select two settings; navigate without applying anything.
				expectStep(term, "1 3\n", selectionPrompt, "--- Database ---");
				const auto pagination = step(term, "1 9\n", valuePrompt);
				CHECK(has(pagination, "Setting: Database / auto_import"));
				const auto paginationFrame = step(term, "\x1b[6~", valuePrompt);
				CHECK(has(paginationFrame, "Setting: pagination"));
				CHECK(!has(pagination, "Size:"));
				expectStep(term, "\x1b[5~", valuePrompt, "Setting: Database / auto_import");
				expectStep(term, "g2\n", valuePrompt, "Setting: pagination");
				expectStep(term, "g1\n", valuePrompt, "Setting: Database / auto_import");
				expectStep(term, "g2\n", valuePrompt, "Setting: pagination");
				expectStep(term, "1001\n", pausePrompt, "Invalid value:");
				CHECK(readFile(config) == original);
				expectStep(term, "\n", valuePrompt, "Current: 2");
				// Resize with a typed value, then submit the preserved buffer.
				const auto typed = term.output.size();
				term.send("3"); waitForInputRow(term, term.waitFor("3", typed));
				const auto resizeStart = term.output.size();
				term.resize(20, 100);
				const auto end = waitForRepaintedInput(term, resizeStart);
				CHECK(inputRow(term, end).ends_with("3"));
				expectStep(term, "\n", continuePrompt, "Updated and saved to:");
				CHECK(has(readFile(config), "pagination = 3\n"));
				expectStep(term, "\n", valuePrompt, "Setting: Database / auto_import");
				// Skip the remaining batch item; no change to its value.
				step(term, "\n", selectionPrompt);
				CHECK(has(readFile(config), "filenames_only = off\n"));
				step(term, "\x1b", selectionPrompt);
				expectStep(term, "3\n", selectionPrompt, "--- Display ---");
				expectStep(term, "1\n", valuePrompt, "Setting: filenames_only");
				step(term, "\x1b", selectionPrompt);
				CHECK(has(readFile(config), "filenames_only = off\n"));
				step(term, "\x1b", selectionPrompt);
				expectStep(term, "4\n", selectionPrompt, "--- History ---");
				expectStep(term, "1\n", valuePrompt, "Setting: History / folder");
				step(term, "\x1b", selectionPrompt);
				expectStep(term, "2\n", valuePrompt, "Setting: History / filter");
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				expectStep(term, "1\n", selectionPrompt, "--- Database ---");
				expectStep(term, "2\n", valuePrompt, "Setting: Database / capacity");
				expectStep(term, "0\n", pausePrompt, "Invalid value:");
				expectStep(term, "\n", valuePrompt, "Current: 1");
				expectStep(term, "11\n", pausePrompt, "Invalid value:");
				expectStep(term, "\n", valuePrompt, "Current: 1");
				expectStep(term, "4\n", continuePrompt, "Updated and saved to:");
				CHECK(has(readFile(config), "capacity = 4\n"));
				step(term, "\n", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				step(term, "r", inputPrompt);
				step(term, "n\n", selectionPrompt);
				CHECK(has(readFile(config), "pagination = 3\n"));
				CHECK(has(readFile(config), "checksum_verification = off\n"));
				expectStep(term, "5\n", selectionPrompt, "--- Write2USB ---");
				expectStep(term, "1\n", valuePrompt, "Setting: checksum_verification");
				expectStep(term, "yes\n", pausePrompt, "Invalid value:");
				CHECK(has(readFile(config), "checksum_verification = off\n"));
				step(term, "\n", valuePrompt);
				expectStep(term, "on\n", continuePrompt, "Updated and saved to:");
				CHECK(has(readFile(config), "checksum_verification = on\n"));
				step(term, "\n", selectionPrompt);
				CHECK(has(readFile(config), "buffered_writes = on\n"));
				expectStep(term, "2\n", valuePrompt, "Setting: buffered_writes");
				expectStep(term, "off\n", continuePrompt, "Updated and saved to:");
				CHECK(has(readFile(config), "buffered_writes = off\n"));
				step(term, "\n", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				const auto display = step(term, "3\n", selectionPrompt);
				CHECK(has(display, "--- Display ---"));
				CHECK(has(display, "write2usb       = compact"));
				CHECK(!has(display, "write2usb_list"));
				expectStep(term, "5\n", valuePrompt, "Setting: Display / write2usb");
				expectStep(term, "full\n", continuePrompt, "Updated and saved to:");
				CHECK(has(readFile(config), "write2usb_list = full\n"));
				step(term, "\n", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				const auto threads = step(term, "6\n", selectionPrompt);
				CHECK(has(threads, "--- Threads ---"));
				CHECK(has(threads, "sorting"));
				CHECK(has(threads, "filtering"));
				CHECK(!has(threads, "list_sorting"));
				CHECK(!has(threads, "list_filtering"));
				checkThreadCap(step(term, "1\n", valuePrompt), 16);
				const auto reduced = step(term, "1\n", continuePrompt);
				checkThreadCap(reduced, 1);
				CHECK(has(reduced, "Updated and saved to:"));
				CHECK(has(readFile(config), "combined_thread_cap = 1\n"));
				step(term, "\n", selectionPrompt);
				checkThreadCap(step(term, "1\n", valuePrompt), 1);
				const auto increased = step(term, "4\n", continuePrompt);
				checkThreadCap(increased, 4);
				CHECK(has(increased, "Updated and saved to:"));
				CHECK(has(readFile(config), "combined_thread_cap = 4\n"));
				step(term, "\n", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", mainPrompt);
			});
			// New process must load the persisted value, not just the old cache.
			runMenuWorkflow(binary, [&](TerminalSession& term) {
				step(term, "4\n", selectionPrompt);
				step(term, "1\n", selectionPrompt);
				expectStep(term, "2\n", valuePrompt, "Current: 4");
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				step(term, "3\n", selectionPrompt);
				expectStep(term, "7\n", valuePrompt, "Current: 3");
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				expectStep(term, "5\n", selectionPrompt, "--- Write2USB ---");
				expectStep(term, "1\n", valuePrompt, "Current: on");
				step(term, "\x1b", selectionPrompt);
				expectStep(term, "2\n", valuePrompt, "Current: off");
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				expectStep(term, "3\n", selectionPrompt, "--- Display ---");
				expectStep(term, "5\n", valuePrompt, "Current: full");
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				step(term, "6\n", selectionPrompt);
				checkThreadCap(step(term, "1\n", valuePrompt), 4);
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				expectStep(term, "3 5\n", selectionPrompt, "--- Display ---");
				expectStep(term, "r", inputPrompt, "Reset selected categories to default?");
				step(term, "n\n", selectionPrompt);
				CHECK(has(readFile(config), "checksum_verification = on\n"));
				step(term, "r", inputPrompt);
				expectStep(term, "y\n", continuePrompt, "Defaults applied");
				CHECK(has(readFile(config), "checksum_verification = off\n"));
				CHECK(has(readFile(config), "buffered_writes = on\n"));
				CHECK(has(readFile(config), "write2usb_list = compact\n"));
				CHECK(has(readFile(config), "pagination = 25\n"));
				CHECK(has(readFile(config), "capacity = 4\n"));
				CHECK(has(readFile(config), "combined_thread_cap = 4\n"));
				step(term, "\n", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				step(term, "r", inputPrompt);
				expectStep(term, "y\n", continuePrompt, "Defaults applied");
				CHECK(has(readFile(config), "pagination = 25\n"));
				CHECK(has(readFile(config), "buffered_writes = on\n"));
				CHECK(has(readFile(config), "checksum_verification = off\n"));
				CHECK(has(readFile(config), "write2usb_list = compact\n"));
				CHECK(has(readFile(config), "combined_thread_cap = 16\n"));
				step(term, "\n", selectionPrompt);
				step(term, "1\n", selectionPrompt);
				expectStep(term, "2\n", valuePrompt, "Current: 1");
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				step(term, "3\n", selectionPrompt);
				expectStep(term, "7\n", valuePrompt, "Current: 25");
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				expectStep(term, "6\n", selectionPrompt, "--- Threads ---");
				checkThreadCap(step(term, "1\n", valuePrompt), 16);
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", mainPrompt);
			});
			checkUnavailableLimit(binary, config);
			std::cout << "PASS: interactive settings, validation and persistence\n";
			return 0;
		} catch (const std::exception& e) {
			std::cerr << isocmd_tests::failureReport("interactive settings", terminal_diagnostics::preview(e.what())); return 1;
		}
	}

	namespace {
		struct Appearance {
			std::string_view accent, settingsAccent, prompt, skin, base;
		};

		constexpr Appearance originalAppearance{
			"\033[1;38;2;235;50;245m", "\033[1;38;2;0;115;215m", "\033[1;38;2;0;115;215m",
			"\033[1;38;2;205;213;237m", "\033[1;38;2;205;213;237m"};
		constexpr Appearance draculaAppearance{
			"\033[1;38;2;96;233;130m", "\033[1;38;2;96;233;130m", "\033[1;38;2;110;128;185m",
			"\033[1;38;2;92;194;200m", "\033[1;38;2;106;128;154m"};
		constexpr Appearance oceanAppearance{
			"\033[1;38;2;130;225;190m", "\033[1;38;2;130;225;190m", "\033[1;38;2;110;140;175m",
			"\033[1;38;2;92;194;200m", "\033[1;38;2;106;128;154m"};

		/**
		 * @brief Check the menu colors after applying the selected theme.
		 */
		void checkMenuAppearance(std::string_view frame, const Appearance& a) {
			CHECK(has(frame, std::string(a.skin)+"+----------------------+"));
			CHECK(has(rawInputRow(frame, frame.size()), a.prompt));
		}

		/**
		 * @brief Check the list colors after changing the appearance settings.
		 */
		void checkListAppearance(std::string_view frame, const Appearance& a, std::size_t cols) {
			const auto row = frame.find(std::string(a.accent)+"theme-fixture.iso");
			CHECK(row != std::string_view::npos);
			const auto end = frame.find('\n', row);
			CHECK(end != std::string_view::npos);
			const auto lineStart = frame.rfind('\n', row);
			CHECK(lineStart != std::string_view::npos);
			CHECK(has(frame.substr(row, end-row), std::string("\033[0m")+std::string(a.base)));
			const auto line = plain(frame.substr(lineStart+1, end-lineStart-1));
			CHECK(visibleWidth(line) < cols);
			if (cols == 80) {
				CHECK(has(line, "…"));
			}
			CHECK(has(rawInputRow(frame, frame.size()), a.prompt));
		}

		/**
		 * @brief Compare the active menu and list palettes with the selected appearance.
		 */
		void checkAppearance(TerminalSession& term, const Appearance& a) {
			auto frame = rawStep(term, "1\n", inputPrompt);
			CHECK(has(frame, "ManageISO"));
			checkMenuAppearance(frame, a);
			frame = rawStep(term, "5\n", selectionPrompt);
			checkListAppearance(frame, a, 120);
			const auto start = term.output.size(); term.resize(20, 80);
			const auto end = waitForRepaintedInput(term, start);
			checkListAppearance(std::string_view(term.output).substr(start, end-start), a, 80);
			const auto wideStart = term.output.size(); term.resize(24, 120);
			const auto wideEnd = waitForRepaintedInput(term, wideStart);
			checkListAppearance(std::string_view(term.output).substr(wideStart, wideEnd-wideStart), a, 120);
			step(term, "\x1b", inputPrompt);
			frame = rawStep(term, "\x1b", mainPrompt);
			CHECK(has(frame, "Main Menu"));
			checkMenuAppearance(frame, a);
		}

		/**
		 * @brief Edit one appearance setting and confirm the resulting screen.
		 */
		void setAppearanceValue(TerminalSession& term, const fs::path& config,
			std::string_view index, std::string_view key, std::string_view value) {
			expectStep(term, std::string(index)+"\n", valuePrompt, std::string("Setting: ")+std::string(key));
			expectStep(term, std::string(value)+"\n", continuePrompt, "Updated and saved to:");
			CHECK(has(readFile(config), std::string(key)+" = "+std::string(value)+"\n"));
			step(term, "\n", selectionPrompt);
		}

		/**
		 * @brief Navigate to the settings used for appearance tests.
		 */
		void enterAppearanceSettings(TerminalSession& term, const Appearance& a) {
			const auto frame = rawStep(term, "4\n", selectionPrompt);
			CHECK(has(frame, std::string(a.settingsAccent)+"=== Settings Editor ==="));
		}
	} // namespace

	/**
	 * @brief Drive the pseudo-terminal scenario for theme changes and palette restoration.
	 */
	int themeWorkflowTest(const char* binary) {
		try {
			const auto home = workflowHome();
			const auto config = home/".config/isocmd/config";
			const auto db = home/".local/share/isocmd/database/iso_commander_database.txt";
			TempDir fixture;
			const auto directory = fixture.path/std::string(100, 'a');
			fs::create_directories(directory);
			const auto iso = directory/"theme-fixture.iso";
			writeFile(iso, "appearance fixture");
			fs::create_directories(config.parent_path()); fs::create_directories(db.parent_path());
			writeFile(config, "base = white\nskin = white\ntheme = original\nauto_import = off\nfilenames_only = off\ncp_mv_rm_list = full\n");
			writeFile(db, iso.string()+"\n");
			runMenuWorkflow(binary, [&](TerminalSession& term) {
				checkAppearance(term, originalAppearance);
				enterAppearanceSettings(term, originalAppearance);
				step(term, "2\n", selectionPrompt);
				setAppearanceValue(term, config, "1", "base", "steel");
				setAppearanceValue(term, config, "2", "skin", "cyan");
				setAppearanceValue(term, config, "3", "theme", "dracula");
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", mainPrompt);
				checkAppearance(term, draculaAppearance);
				enterAppearanceSettings(term, draculaAppearance);
				step(term, "2\n", selectionPrompt);
				setAppearanceValue(term, config, "3", "theme", "ocean");
				step(term, "\x1b", selectionPrompt);
				step(term, "\x1b", mainPrompt);
				checkAppearance(term, oceanAppearance);
			});
			// A fresh process must reproduce the selected palette before any edit.
			runMenuWorkflow(binary, [&](TerminalSession& term) {
				checkAppearance(term, oceanAppearance);
				enterAppearanceSettings(term, oceanAppearance);
				step(term, "r", inputPrompt);
				expectStep(term, "y\n", continuePrompt, "Defaults applied");
				const auto saved = readFile(config);
				CHECK(has(saved, "base = white\n") && has(saved, "skin = white\n") && has(saved, "theme = original\n"));
				step(term, "\n", selectionPrompt);
				step(term, "\x1b", mainPrompt);
				checkAppearance(term, originalAppearance);
			});
			CHECK(readFile(iso) == "appearance fixture");
			std::cout << "PASS: interactive themes, palette, resize and persistence\n";
			return 0;
		} catch (const std::exception& e) {
			std::cerr << isocmd_tests::failureReport("interactive appearance", terminal_diagnostics::preview(e.what())); return 1;
		}
	}
} // namespace isocmd_tests
