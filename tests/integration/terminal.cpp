// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file terminal.cpp
 * @brief Provides child prompts for PTY input, resize and restoration tests.
 */

#include "../common/threadFaults.h"

import isocmd.input.lineEditor.lineEditor;
import isocmd.ui.display.promptResize;
import isocmd.ui.cli.terminalSize;
import isocmd.input.terminalControl;
import isocmd.search.ui.search;

namespace isocmd_tests {

	namespace {
		int backgroundChecks = 0;

		/**
		 * @brief Provide a prior editor callback for restoration checks.
		 */
		int previousHook() {

			++backgroundChecks;
			return 0;

		}

		/**
		 * @brief Exercise horizontal scrolling with a long prompt and editable input.
		 */
		void longInputPrompt() {

			// Exercise the fixed-row renderer with bracketed paste.
			const std::string prompt = "HEADER\n\001\033[32m\002LONG> \001\033[0m\002";
			auto line = editLineWithResize(prompt, [] {
				std::cout << "\033[H\033[2JLONG-REPAINT\nHEADER" << std::flush;
			});
			const std::string expected = "XSTART-OF-INPUT" + std::string(160, 'a') +
				"TYPED-END!" + std::string(2400, 'b') + "PASTE-END@" +
				"\nmultiline\nPASTE-FINAL#";
			CHECK(line && std::string_view(*line) == expected);

			std::cout << "TEST-LONG-INPUT-PASS\n" << std::flush;

		}

		/**
		 * @brief Exercise cursor positioning at the input overflow boundary.
		 */
		void overflowSpacePrompt() {

			const std::string prompt = "\001\033[32m\002" + std::string(29, 'p') + "> \001\033[0m\002";
			auto line = editLineWithResize(prompt);
			const std::string expected = "X" + std::string(160, 'a') + " " + std::string(84, 'b');
			CHECK(line && std::string_view(*line) == expected);
			std::cout << "TEST-OVERFLOW-SPACE-PASS\n" << std::flush;

		}

		/**
		 * @brief Exercise the input style while a resize clips the prompt label.
		 */
		void clippedPromptColor() {

			// The last escape sets the input style, past any clipping point.
			const std::string prompt = "\001\033[32m\002" + std::string(40, 'p') + "> \001\033[1;35m\002";
			auto line = editLineWithResize(prompt);
			CHECK(line && std::string_view(*line) == "xyz");
			std::cout << "TEST-CLIPPED-PROMPT-PASS\n" << std::flush;

		}

	}

	/**
	 * @brief Run the child process for input rendering and resizing.
	 */
	int terminalChild() {

		editorEventHook = previousHook;
		const auto oldTab = editorKeySequenceHandler("\t");
		const auto oldCatch = editorCatchSigwinch;
		const auto oldResizeHook = editorResizeHook;
		const int oldWakeFd = editorResizeWakeFd;
		const auto oldRedisplay = editorRedisplayHook;
		posix::SignalAction oldWinch{}, after{};
		CHECK(posix::sigaction(posix::kSIGWINCH, nullptr, &oldWinch) == 0);
		int repaints = 0;
		bool eventDriven = true;
		auto line = editLineWithResize("TEST> ", [&] {
			eventDriven = eventDriven && editorResizeWakeFd >= 0;
			++repaints;
			const auto size = terminalSize();
			std::cout << "\nTEST-REPAINT " << size.rows << ' ' << size.cols << '\n' << std::flush;
		}, true);
		CHECK(line && std::string_view(*line) == "abXcdef"); CHECK(repaints >= 4 && eventDriven);
		CHECK(editorEventHook == previousHook && editorCatchSigwinch == oldCatch);
		CHECK(editorResizeHook == oldResizeHook && backgroundChecks > 0);
		CHECK(editorResizeWakeFd == oldWakeFd);
		CHECK(editorRedisplayHook == oldRedisplay);
		CHECK(editorKeySequenceHandler("\t") == oldTab);
		CHECK(posix::sigaction(posix::kSIGWINCH, nullptr, &after) == 0 && posix::signalHandler(after) == posix::signalHandler(oldWinch));
		std::cout << "TEST-TERMINAL-PASS\n" << std::flush;
		longInputPrompt();
		overflowSpacePrompt();
		clippedPromptColor();
		auto unicode = editLineWithResize("UNICODE ↵ Ω> ");
		CHECK(unicode && std::string_view(*unicode) == "é界");
		std::cout << "TEST-UNICODE-PASS\n" << std::flush;
		CHECK(editorRedisplayHook == oldRedisplay);
		return 0;

	}

	/**
	 * @brief Holds a stable count during resize, then finishes on explicit PTY input.
	 */
	static void runSearchProgressFixture(const char* label) {

		std::atomic<std::size_t> count{500};
		const auto uiThread = std::this_thread::get_id();
		disableInput();
		const auto error = runSearchWithProgress([&] {
			CHECK(std::this_thread::get_id() != uiThread);
			char byte{};
			posix::ssize_t n;
			do { n = posix::read(posix::kSTDIN_FILENO, &byte, 1); }
			while (n < 0 && posix::error() == posix::kEINTR);
			CHECK(n == 1 && byte == 'x');
			count = 900;
		}, count, [&] {
			CHECK(std::this_thread::get_id() == uiThread);
			printRepaintedCallerPrompt(std::string("FolderPaths ") + label, "/tmp/long-path;/home/", "\033[0m");
		});
		CHECK(!error);
		restoreInput();
		CHECK(count == 900);

	}

	static void searchCoordinatorLifecycle() {
		ThreadFaultScope fault(1);
		std::atomic<std::size_t> count{0};
		const auto operation = [&] { ++count; };
		const auto error = runSearchWithProgress(operation, count, [] {});
		CHECK(error == std::errc::resource_unavailable_try_again);
		CHECK(count == 0 && !fault.started && !fault.joined);
		CHECK(!runSearchWithProgress(operation, count, [] {}));
		CHECK(count == 1 && fault.attempts == 2);
		CHECK(fault.started == 1 && fault.joined == 1);
	}

	/**
	 * @brief Run the child process for search progress and clipping.
	 */
	int searchProgressChild() {

		posix::SignalAction before{}, after{};
		CHECK(posix::sigaction(posix::kSIGWINCH, nullptr, &before) == 0);
		for (const auto* label : {"ISO", "IMAGE"}) {
			runSearchProgressFixture(label);
			CHECK(posix::sigaction(posix::kSIGWINCH, nullptr, &after) == 0);
			CHECK(posix::signalHandler(before) == posix::signalHandler(after));
		}
		searchCoordinatorLifecycle();
		CHECK(posix::sigaction(posix::kSIGWINCH, nullptr, &after) == 0);
		CHECK(posix::signalHandler(before) == posix::signalHandler(after));
		std::cout << "\nTEST-SEARCH-PROGRESS-PASS\n" << std::flush;
		return 0;

	}

}
