// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"
#include "terminalSession.h"

namespace isocmd_tests {
	using namespace terminal_detail;

	/** @brief Require only changed snapshots to repaint and retain an interior edit position. */
	static std::size_t checkLiveRefresh(TerminalSession& term, std::size_t end) {
		const auto liveStart = end;
		end = waitForNewInput(term, end);
		CHECK(has(listFrame(term, liveStart, end), "Removable USB Block Devices:"));
		CHECK(has(listFrame(term, liveStart, end), "No devices detected!"));
		CHECK(!has(listFrame(term, liveStart, end), "/dev/zero"));
		term.send("1>\033[D2");
		end = waitForInputRow(term, term.waitFor("12>", end));
		const auto inserted = end;
		end = waitForRepaintedInput(term, inserted);
		CHECK(has(listFrame(term, inserted, end), "/dev/zero"));
		CHECK(has(listFrame(term, inserted, end), "[BUSY]"));
		CHECK(inputRow(term, end).ends_with("12>"));
		const auto released = end;
		end = waitForRepaintedInput(term, released);
		CHECK(has(listFrame(term, released, end), "/dev/zero"));
		CHECK(!has(listFrame(term, released, end), "[BUSY]"));
		const auto removed = end;
		end = waitForRepaintedInput(term, removed);
		CHECK(!has(listFrame(term, removed, end), "/dev/zero"));
		CHECK(inputRow(term, end).ends_with("12>"));
		// A preserved cursor inserts before the trailing delimiter after all three repaints.
		term.send("3");
		end = waitForInputRow(term, term.waitFor("123>", end));
		CHECK(inputRow(term, end).ends_with("123>"));
		term.send("\x1b");
		end = term.waitFor("TEST-LIVE-DEVICES-DONE", end);
		return end;
	}

	/** @brief Reject excess targets before confirmation and allow editing at the limit. */
	static std::size_t checkMappedJobLimit(TerminalSession& term, std::size_t start) {
		auto end = waitForNewInput(term, start);
		const std::string allowed = "1>/dev/zero;1>/dev/null";
		const auto oversized = allowed + ";1>/dev/full";
		term.send(oversized + "\n");
		const auto pause = term.waitFor(terminal_sync::pause, end);
		const auto error = plain(std::string_view(term.output).substr(end, pause - end));
		CHECK(has(error, "selection limit is 2 (current active threads)."));
		CHECK(!has(error, "ERASE ALL DATA"));
		term.send("\n");
		end = waitForNewInput(term, pause);
		CHECK(inputRow(term, end).ends_with(oversized));
		term.send("\x15" + allowed + "\n");
		const auto confirm = waitForNewInput(term, end);
		CHECK(has(listFrame(term, end, confirm), "ERASE ALL DATA"));
		term.send("y\n");
		return term.waitFor("TEST-JOB-LIMIT-DONE", confirm);
	}

	/** @brief A missing target rejects both pairs and reopens selection with fresh devices. */
	static std::size_t checkChangedTarget(TerminalSession& term, std::size_t start) {
		auto end = waitForNewInput(term, start);
		CHECK(has(listFrame(term, start, end), "/dev/zero"));
		term.send("1>/dev/null;2>/dev/zero\n");
		end = waitForNewInput(term, end);
		term.send("y\n");
		end = term.waitFor("Device validation failed", end);
		end = term.waitFor(terminal_sync::pause, end);
		term.send("\n");
		const auto retry = waitForNewInput(term, end);
		const auto frame = listFrame(term, end, retry);
		CHECK(has(frame, "/dev/null") && has(frame, "/dev/full"));
		CHECK(!has(frame, "/dev/zero"));
		CHECK(!has(inputRow(term, retry), "1>/dev/null"));
		term.send("\x1b");
		return term.waitFor("TEST-CHANGED-TARGET-DONE", retry);
	}

	/**
	 * @brief Check the elapsed time reported for the USB batch.
	 */
	static void checkWriteElapsed(const std::string& frame, int i) {
		// The slowest device takes 200 ms to write and another 400 ms
		// to verify, even when verification fails. The summary must
		// not stop at write completion or another device finishing.
		const std::string elapsedLabel = "Time Elapsed: ";
		const auto elapsedPos = frame.find(elapsedLabel);
		CHECK(elapsedPos != std::string::npos);
		const double elapsed = std::stod(frame.substr(elapsedPos+elapsedLabel.size()));
		CHECK(elapsed >= (i<2 ? 0.6 : 0.2));
	}

	/**
	 * @brief Verify the reported USB transfer speed and its units.
	 */
	static void checkWriteSpeed(const std::string& frame, int i) {
		if (i == 1) {
			CHECK(has(frame, "[⠶⠶⠶⠶⠶] FAIL"));
		}
		if (i == 2) {
			CHECK(has(frame, "[▇▇░░░] FAIL"));
		}
		if (i == 0) {
			CHECK(has(frame, "[⠶⠶⠶⠶⠶] PASS") && has(frame, "21.0 MB/s (avg)") && !has(frame, "104.9 MB/s (avg)"));
		}
		if (i == 3) {
			CHECK(has(frame, "[▇▇▇▇▇] DONE") && !has(frame, "PASS") && has(frame, "21.0 MB/s (avg)"));
		}
	}

	/**
	 * @brief Compare the aggregate USB outcome with the simulated device results.
	 */
	static void checkWriteResult(const std::string& frame, int i) {
		const bool successful = i == 0 || i == 3 || i == 4;
		CHECK(has(frame, successful?"COMPLETED":i == 1?"PARTIAL":"FAILED"));
		CHECK(has(frame, i == 2?"Written: 0/3":"Written: 3/3"));
		if (i == 3) {
			CHECK(!has(frame, "Verified:"));
		} else {
			CHECK(has(frame, i == 0?"Verified: 3/3":i == 1?"Verified: 2/3":"Verified: 0/3"));
		}
		if (i == 4) {
			CHECK(has(frame, "[     ] N/A"));
			CHECK(!has(frame, "FAIL"));
			CHECK(has(frame, "Written: 3/3 | Verified: 0/3 | Time Elapsed: "));
			CHECK(!has(frame, "(N/A") && !has(frame, "PCLMULQDQ") && !has(frame, "SSSE3"));
		}
		checkWriteElapsed(frame, i);
		CHECK(has(frame, "iso2.iso") && has(frame, "iso10.iso"));
		checkWriteSpeed(frame, i);
		CHECK(has(frame, "/dev/full") && has(frame, "/dev/zero") && has(frame, "/dev/null"));
	}

	/**
	 * @brief Check that selected ISO paths shrink and expand during the same prompt.
	 */
	static std::size_t checkSelectedIsoResize(TerminalSession& term, unsigned short restoreCols) {
		constexpr auto full = " 1> /fixture/selected/images/collection/playstation/samples/iso2.iso (200.00 B)";
		const auto start = term.output.size();
		term.resize(24, 60);
		const auto end = waitForRepaintedInput(term, start);
		const auto narrow = listFrame(term, start, end);
		CHECK(has(narrow, " 1> …") && has(narrow, "/samples/iso2.iso (200.00 B)"));
		CHECK(!has(narrow, full));
		const auto restored = term.output.size();
		term.resize(24, restoreCols);
		const auto next = waitForRepaintedInput(term, restored);
		CHECK(has(listFrame(term, restored, next), full));
		return next;
	}

	/**
	 * @brief Drive the pseudo-terminal scenario for USB mapping and confirmation.
	 */
	int writeUiTest(const char* binary) {
		try {
			TerminalSession term(binary, "--write-ui-child", 120);
			try {
				auto end = waitForNewInput(term);
				CHECK(has(listFrame(term, 0, end), "iso2.iso"));
				// One Tab completes a unique index and the common device prefix.
				term.send("1\t");
				end = waitForInputRow(term, term.waitFor("1>/dev/", end));
				CHECK(inputRow(term, end).ends_with("1>/dev/"));
				end = checkSelectedIsoResize(term, 120);
				CHECK(inputRow(term, end).ends_with("1>/dev/"));
				term.send("z\t");
				end = waitForInputRow(term, term.waitFor("1>/dev/zero", end));
				CHECK(inputRow(term, end).ends_with("1>/dev/zero"));
				// The previous Tab completed the device. A consecutive Tab adds the
				// separator and the only remaining ISO/device pair.
				term.send("\t");
				end = waitForInputRow(term, term.waitFor("1>/dev/zero;2>/dev/null", end));
				CHECK(inputRow(term, end).ends_with("1>/dev/zero;2>/dev/null"));
				term.send("\x1b");
				end = term.waitFor("TEST-MAPPING-CANCELLED", end);
				end = checkLiveRefresh(term, end);
				end = checkChangedTarget(term, end);
				end = checkMappedJobLimit(term, end);
				const auto busyStart = end;
				end = waitForNewInput(term, end);
				CHECK(has(listFrame(term, busyStart, end), "[BUSY]"));
				term.send("1>/dev/null;1>/dev/null\n");
				end = term.waitFor("used multiple times", end); end = term.waitFor(terminal_sync::pause, end);
				term.send("\n"); end = waitForNewInput(term, end);
				const std::string mapping = "1>/dev/zero;2>/dev/null;1>/dev/full";
				const auto confirmStart = end;
				term.send(mapping+"\n"); end = waitForNewInput(term, end);
				const auto confirmation = listFrame(term, confirmStart, end);
				CHECK(has(confirmation, "Removable USB Block Devices:"));
				CHECK(!has(confirmation, "[BUSY]"));
				const auto resizeStart = end;
				end = checkSelectedIsoResize(term, 100);
				CHECK(!has(listFrame(term, resizeStart, end), "[BUSY]"));
				term.send("n\n"); end = waitForNewInput(term, end);
				// Declining retains the input for editing; resubmit it unchanged.
				CHECK(inputRow(term, end).ends_with(mapping)); term.send("\n"); end = waitForNewInput(term, end);
				const auto afterConfirm = term.output.size(); term.send("y\n");
				for (int i = 0;i<5;++i) {
					const auto startResult = i == 0?afterConfirm:end;
					end = term.waitFor("TEST-WRITE-RESULT-"+std::to_string(i), startResult);
					const auto frame = plain(std::string_view(term.output).substr(startResult, end-startResult));
					checkWriteResult(frame, i);
					term.send("\n");
				}
				end = term.waitFor("TEST-ASYNC-CANCELLATION-PASS", end);
				end = term.waitFor("TEST-VERIFY-OFF", end);
				end = waitForNewInput(term, end);
				term.send("1>/dev/zero;2>/dev/null\n"); end = waitForNewInput(term, end);
				term.send("y\n");
				term.waitFor("TEST-WRITE-UI-PASS", end); term.waitForExit();
				// Changed-target and job-limit checks add three sessions each to the
				// original nine sessions: initial cancellation, live refresh,
				// mapping attempt, retry, confirmation, decline/retry, confirmation,
				// and the final mapping/confirmation pair.
				std::size_t sessions = 0;
				for (std::size_t pos = 0; (pos = term.output.find(terminal_sync::input, pos)) != std::string::npos;
					pos += std::string_view(terminal_sync::input).size()) {
					++sessions;
				}
				CHECK(sessions == 15);
			} catch (...) { printOutput(term.output); throw; }
			std::cout<<"PASS: USB mapping, confirmation and task results\n";
			return 0;
		} catch (const std::exception& e) { std::cerr << isocmd_tests::failureReport("USB write UI", terminal_diagnostics::preview(e.what())); return 1; }
	}
} // namespace isocmd_tests
