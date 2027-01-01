// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"

import isocmd.frontend.util.terminal.textWidth;

#include "terminalSession.h"

namespace isocmd_tests {
	using namespace terminal_detail;

	/**
	 * Compact layout: minimum padding to right-align speeds across the frame.
	 */
	/**
	 * @brief Check the spacing between transfer rates and their units.
	 */
	static void checkSpeedSpacing(const std::string& text) {
		std::istringstream rows(text); std::string row;
		std::size_t count = 0;
		std::size_t speedEndColumn = 0;
		std::size_t minGap = std::string::npos;
		while (std::getline(rows, row)) {
			if (!has(row, "/dev/")) {
				continue;
			}
			auto unit = row.find(" MB/s");
			if (unit == std::string::npos) {
				unit = row.find(" kB/s");
			}
			if (unit == std::string::npos) {
				unit = row.find(" GB/s");
			}
			CHECK(unit != std::string::npos);
			const auto barEnd = row.rfind(']', unit);
			CHECK(barEnd != std::string::npos);
			const auto statusStart = row.find_first_not_of(' ', barEnd + 1);
			CHECK(statusStart == barEnd + 2);
			const auto statusEnd = row.find(' ', statusStart);
			CHECK(statusEnd != std::string::npos && statusEnd <= statusStart + 4);
			const auto speedStart = row.find_first_not_of(' ', statusEnd);
			CHECK(speedStart != std::string::npos && speedStart > statusEnd);
			CHECK(speedStart < unit);
			minGap = std::min(minGap, speedStart - statusEnd);
			CHECK(row[speedStart] >= '0' && row[speedStart] <= '9');
			const auto column = visibleWidth(row.substr(0, unit + 5));
			if (count == 0) {
				speedEndColumn = column;
			} else {
				CHECK(column == speedEndColumn);
			}
			++count;
		}
		CHECK(count == 3);
		CHECK(minGap == 1);
	}

	/**
	 * @brief Check the device rows shown before substantial progress is reported.
	 */
	static void checkInitialProgress(const std::string& frame) {
		CHECK(has(frame, "▄░░░░") && has(frame, "[⠶⠶⠆  ]") && has(frame, "▇▇▇▇▄"));
		CHECK(has(frame, "10%") && has(frame, "] 50%") && !has(frame, "CHK") && has(frame, "99%") && has(frame, "12.9 MB/s"));
		CHECK(has(frame, "very-long-fixture-image-for-resize-testing.iso"));
		CHECK(has(frame, "2.1 GB/s"));
		checkSpeedSpacing(frame);
	}

	/**
	 * @brief Check changing transfer percentages, speeds and progress glyphs.
	 */
	static void checkLiveProgressFrames(TerminalSession& term, std::size_t& start) {
		auto frame = screenFrame(term, start, "52.4 kB/s");
		checkInitialProgress(frame);
		start = term.output.size(); term.resize(20, 55);
		frame = screenFrame(term, start, "Processing");
		CHECK(!has(frame, "very-long-fixture-image-for-resize-testing.iso") && has(frame, "…"));
		std::istringstream lines(frame); std::string line;
		while (std::getline(lines, line)) {
			if (has(line, "/dev/")) {
				CHECK(visibleWidth(line) <= 54);
			}
		}
		start = term.output.size(); term.resize(24, 120);
		frame = screenFrame(term, start, "very-long-fixture-image-for-resize-testing.iso");
		CHECK(has(frame, "99%"));
		checkSpeedSpacing(frame);
		term.send("\n"); frame = screenFrame(term, start, "100% 13.4 GB/s");
		// The longest speed follows a full-width percentage by one space.
		CHECK(has(frame, "100% 13.4 GB/s") && has(frame, "] 5%"));
		checkSpeedSpacing(frame);
	}

	/**
	 * @brief Check the device statuses displayed when writing is interrupted.
	 */
	static void checkInterruptedWriteFrames(TerminalSession& term, std::size_t& start) {
		term.send("\n"); auto frame = screenFrame(term, start, "INTERRUPTED");
		checkSpeedSpacing(frame);
		CHECK(has(frame, "Written: 3/3 | Verified: 1/3") && has(frame, "PASS") && has(frame, "FAIL") && has(frame, "] CXL ") && has(frame, "(avg)"));
		CHECK(has(frame, "[⠶⠶⠶  ] CXL"));
		CHECK(has(frame, "[⠶⠶⠶⠶⠶] FAIL"));
		CHECK(has(frame, "52.4 kB/s (avg)") && !has(frame, "104.9 MB/s (avg)"));
		CHECK(has(frame, "13.4 GB/s"));
		start = term.output.size(); term.resize(20, 100);
		frame = screenFrame(term, start, "INTERRUPTED"); CHECK(has(frame, "Written: 3/3 | Verified: 1/3") && has(frame, "[⠶⠶⠶  ] CXL "));
	}

	/**
	 * @brief Inspect the final USB screen while it waits for acknowledgement.
	 */
	static void checkPausedWriteFrame(TerminalSession& term, std::size_t& start) {
		// The pause owns resizing now. Its outer frame must contain both
		// the frozen USB results and the continuation prompt.
		term.send("\n");
		term.waitFor(terminal_sync::pause, start);
		const auto pauseStart = term.output.size();
		start = pauseStart; term.resize(24, 110);
		const auto frame = screenFrame(term, start, "INTERRUPTED");
		CHECK(has(frame, "Written: 3/3 | Verified: 1/3") && has(frame, "to continue..."));
		CHECK(has(frame, "[⠶⠶⠶  ] CXL"));
		const auto begin = term.output.find("\033[?2026h", pauseStart);
		CHECK(begin < start && term.output.find("\033[?2026h", begin+1) >= start);
		term.waitFor(terminal_sync::pause, start);
	}

	/**
	 * @brief Check the rows shown for the remaining write phases.
	 */
	static void checkRemainingWriteFrames(TerminalSession& term, std::size_t& start) {
		for (const auto* status : {"PARTIAL", "COMPLETED"}) {
			start = term.output.size(); term.send("\n");
			const auto frame = screenFrame(term, start, status);
			CHECK(!has(frame, "CXL") && !has(frame, "INTERRUPTED"));
			if (std::string_view(status) == "PARTIAL") {
				CHECK(has(frame, "[⠶⠶⠶  ] FAIL"));
			}
		}
		start = term.output.size();
		term.send("\n");
		const auto frame = screenFrame(term, start, "COMPLETED");
		CHECK(has(frame, "[     ] N/A") && has(frame, "Written: 3/3 | Verified: 2/3"));
		CHECK(!has(frame, "CXL") && !has(frame, "INTERRUPTED"));
	}

	/**
	 * @brief Drive the pseudo-terminal scenario for USB progress and cancellation.
	 */
	int progressScreenTest(const char* binary) {
		try {
			TerminalSession term(binary, "--progress-child", 120);
			try {
				std::size_t start = 0;
				checkLiveProgressFrames(term, start);
				checkInterruptedWriteFrames(term, start);
				checkPausedWriteFrame(term, start);
				checkRemainingWriteFrames(term, start);
				term.send("\n"); term.waitFor("TEST-PROGRESS-PASS", start); term.waitForExit();
			} catch (...) { printOutput(term.output); throw; }
			std::cout<<"PASS: USB progress, cancellation and resize\n";
			return 0;
		} catch (const std::exception& e) { std::cerr << isocmd_tests::failureReport("USB progress screen", terminal_diagnostics::preview(e.what())); return 1; }
	}

	/**
	 * @brief Checks frozen progress and the actual final successful count, including after resize.
	 */
	static void checkInterruptedProgress(TerminalSession& term, std::size_t& start, bool trackBytes) {
		constexpr std::string_view progress = "] 60% (3/10)";
		const std::string_view finalProgress = trackBytes ? "] 90% (4/10)" : "] 80% (4/10)";
		auto frame = screenFrame(term, start, progress);
		CHECK(!has(frame, "Skipped:"));
		const auto frameStart = term.output.rfind("\033[?2026h", start);
		CHECK(frameStart != std::string::npos);
		const auto raw = std::string_view(term.output).substr(frameStart, start-frameStart);
		CHECK(has(raw, "\033[K") && !has(raw, "\r\033[2K"));
		if (trackBytes) {
			CHECK(has(frame, "Processed: 200.00 B / 1000.00 B"));
		}
		const auto cancelStart = start;
		term.send("\x03");
		frame = screenFrame(term, start, "INTERRUPTED");
		CHECK(has(frame, finalProgress) && !has(frame, "Skipped:"));
		if (trackBytes) {
			CHECK(has(frame, "Processed: 900.00 B / 1000.00 B"));
		}
		const auto prompt = waitForNewInput(term, start);
		const auto output = plain(std::string_view(term.output).substr(cancelStart, prompt-cancelStart));
		CHECK(!has(output, "100%") && has(output, finalProgress) && !has(output, "Skipped:"));
		start = term.output.size();
		term.resize(24, trackBytes ? 120 : 100);
		frame = screenFrame(term, start, "INTERRUPTED");
		CHECK(has(frame, finalProgress) && !has(frame, "Skipped:"));
		if (trackBytes) {
			CHECK(has(frame, "Processed: 900.00 B / 1000.00 B"));
		}
		term.send("n\n");
	}

	/** @brief Finishing the bytes early must not complete the task bar, even on cancellation. */
	static void checkPrematureCompletion(TerminalSession& term, std::size_t& start) {
		auto frame = screenFrame(term, start, "] 99% (3/10)");
		CHECK(has(frame, "Processed: 1000.00 B / 1000.00 B"));
		const auto begin = start;
		term.send("\x03");
		frame = screenFrame(term, start, "INTERRUPTED");
		CHECK(has(frame, "] 99% (4/10)"));
		CHECK(!has(plain(std::string_view(term.output).substr(begin, start-begin)), "100%"));
		start = waitForNewInput(term, start);
		term.send("n\n");
	}

	/** @brief Failed and partial batches use actual byte counts in their final reports. */
	static void checkFailedProgress(TerminalSession& term, std::size_t& start) {
		auto frame = screenFrame(term, start, "FAILED");
		CHECK(has(frame, "] 100% (0/10)") && has(frame, "Processed: 0.00 B / 10.00 B"));
		CHECK(has(frame, "Speed: 0.0 kB/s (avg)"));
		start = waitForNewInput(term, start);
		term.send("n\n");
		frame = screenFrame(term, start, "PARTIAL");
		CHECK(has(frame, "] 100% (4/10)") && has(frame, "Processed: 4.00 B / 10.00 B"));
		start = waitForNewInput(term, start);
		term.send("n\n");
	}

	/** @brief EOF on redirected stdin must not cause unbounded progress frames. */
	static void checkRedirectedProgress(TerminalSession& term, std::size_t& start) {
		const auto begin = start;
		const auto frame = screenFrame(term, start, "COMPLETED");
		CHECK(has(frame, "] 100% (713400/713400)"));
		CHECK(has(frame, "Processed: 0.00 B / 0.00 B") && has(frame, "Speed: 0.0 kB/s (avg)"));
		const auto output = plain(std::string_view(term.output).substr(begin, start-begin));
		CHECK(!has(output, "nan") && !has(output, "inf"));
		std::size_t frames = 0;
		for (std::size_t pos = 0; (pos = output.find(" Time: ", pos)) != std::string::npos; ++pos) {
			++frames;
		}
		// The worker takes about 400 ms; allow ample slack for scheduling delays.
		CHECK(frames > 0 && frames <= 64);
	}

	/**
	 * @brief History navigation must leave the typed confirmation unchanged.
	 */
	static void checkVerboseHistoryDisabled(TerminalSession& term, std::size_t& start) {
		const auto label = inputRow(term, start);
		CHECK(!label.empty());
		term.send("n");
		start = waitForInputRow(term, start);
		CHECK(inputRow(term, start) == label + "n");
		for (const auto* key : {"\033[A", "\033[B", "\033[5~", "\033[6~", "\033OA", "\033OB"}) {
			term.send(key);
			start = waitForInputRow(term, start);
			CHECK(inputRow(term, start) == label + "n");
		}
		term.send("\n");
	}

	/**
	 * @brief Drive the pseudo-terminal scenario for batch progress and final reports.
	 */
	int sharedProgressTest(const char* binary) {
		try {
			TerminalSession term(binary, "--shared-progress-child", 120);
			try {
				std::size_t start = 0;
				checkInterruptedProgress(term, start, false);
				checkInterruptedProgress(term, start, true);
				checkPrematureCompletion(term, start);
				auto frame = screenFrame(term, start, "INTERRUPTED");
				CHECK(has(frame, "] 20% (2/10)"));
				start = waitForNewInput(term, start);
				checkVerboseHistoryDisabled(term, start);
				frame = screenFrame(term, start, "COMPLETED");
				CHECK(has(frame, "] 100% (10/10)"));
				start = waitForNewInput(term, start);
				term.send("n\n");
				for (const auto& [status, progress] : std::array<std::pair<std::string_view, std::string_view>, 2>{{
					{"COMPLETED", "] 100% (10/10)"}, {"PARTIAL", "] 100% (4/10)"}
				}}) {
					frame = screenFrame(term, start, status);
					CHECK(has(frame, progress) && !has(frame, "INTERRUPTED"));
					start = waitForNewInput(term, start);
					term.send("n\n");
				}
				checkFailedProgress(term, start);
				frame = screenFrame(term, start, "SKIPPED");
				CHECK(has(frame, "] 100% (0/10)") && !has(frame, "Skipped:"));
				start = waitForNewInput(term, start);
				term.send("n\n");
				frame = screenFrame(term, start, "SKIPPED");
				CHECK(has(frame, "] 100% (0/10)") && !has(frame, "Skipped:"));
				CHECK(has(frame, "Processed: 0.00 B / 1000.00 B"));
				CHECK(has(frame, "Speed: 0.0 kB/s (avg)"));
				start = waitForNewInput(term, start);
				term.send("n");
				start = waitForInputRow(term, start);
				CHECK(inputRow(term, start).ends_with("n"));
				// The final fixture blocks SIGWINCH, including at a width
				// too narrow for the report. The typed answer must survive.
				for (unsigned short cols : {50, 25, 7, 100}) {
					const auto resizeStart = term.output.size();
					term.resize(24, cols);
					if (cols >= 8) {
						start = resizeStart;
						frame = screenFrame(term, start, "SKIPPED");
						if (cols >= 50) {
							CHECK(has(frame, "] 100% (0/10)") && !has(frame, "Skipped:"));
						}
					}
					start = waitForRepaintedInput(term, resizeStart);
					CHECK(inputRow(term, start).ends_with("n"));
				}
				term.send("\n");
				checkRedirectedProgress(term, start);
				term.waitFor("TEST-SHARED-PROGRESS-PASS", start);
				term.waitForExit();
			} catch (...) { printOutput(term.output); throw; }
			std::cout << "PASS: shared progress accounting, cancellation, redirected input, resize and history\n";
			return 0;
		} catch (const std::exception& e) { std::cerr << isocmd_tests::failureReport("shared progress", terminal_diagnostics::preview(e.what())); return 1; }
	}

	/**
	 * @brief Checks committed frames, including a one-column terminal and unchanged counts.
	 */
	static void checkSearchProgressFrame(TerminalSession& term, std::size_t& start,
		std::string_view label, unsigned short cols,
		std::size_t count) {
		constexpr std::string_view clear = "\033[2J\033[3J\033[H";
		constexpr std::string_view noWrap = "\033[?7l", wrap = "\033[?7h";
		const auto full = term.waitFor(clear, start);
		const auto row = term.waitFor(noWrap, full);
		const auto rowEnd = term.waitFor(wrap, row) - wrap.size();
		const auto commit = term.waitFor("\033[?2026l", rowEnd);
		const auto header = plain(std::string_view(term.output).substr(full, row - full));
		CHECK(has(header, std::string("FolderPaths ") + std::string(label)));
		CHECK(has(header, "/tmp/long-path;/home/"));
		const auto text = plain(std::string_view(term.output).substr(row, rowEnd - row));
		const auto expected = "Total files processed: " + std::to_string(count);
		CHECK(text == expected.substr(0, cols - 1));
		start = commit;
	}

	/**
	 * @brief Drive the pseudo-terminal scenario for search progress and clipping.
	 */
	int searchProgressTest(const char* binary) {
		try {
			TerminalSession term(binary, "--search-progress-child", 80);
			try {
				std::size_t start = 0;
				for (const auto* label : {"ISO", "IMAGE"}) {
					checkSearchProgressFrame(term, start, label, 80, 500);
					for (const auto& [rows, cols] : std::array<std::pair<unsigned short, unsigned short>, 5>{{
						{18, 12}, {6, 1}, {30, 50}, {10, 50}, {24, 80}}}) {
						term.resize(rows, cols);
						checkSearchProgressFrame(term, start, label, cols, 500);
					}
					term.send("x");
					checkSearchProgressFrame(term, start, label, 80, 900);
				}
				term.waitFor("TEST-SEARCH-PROGRESS-PASS", start);
				term.waitForExit();
			} catch (...) { printOutput(term.output); throw; }
			std::cout << "PASS: live ISO/image progress resize, clipping and final counts\n";
			return 0;
		} catch (const std::exception& e) { std::cerr << isocmd_tests::failureReport("search progress", terminal_diagnostics::preview(e.what())); return 1; }
	}
} // namespace isocmd_tests
