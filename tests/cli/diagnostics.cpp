// SPDX-License-Identifier: GPL-3.0-or-later
#include "runner.h"

namespace isocmd_tests::cli {
	static std::string location(std::source_location check, std::source_location defined) {
		return std::format("{}:{}: Expected format: {}:{}\n",
			check.file_name(), check.line(), defined.file_name(), defined.line());
	}

	bool ExpectedText::matches(std::string_view actual, std::source_location check) const {
		if (actual == text) { return true; }
		throw std::runtime_error(location(check, defined) + comparison::difference(actual, text));
	}

	bool ExpectedText::matchesPrefix(std::string_view actual, std::source_location check) const {
		return matches(actual.substr(0, text.size()), check);
	}

	/** @brief Anchor a missing fragment's preview at its longest matching prefix. */
	bool ExpectedText::presentIn(std::string_view actual, std::source_location check) const {
		if (actual.contains(text)) { return true; }
		const std::string_view fragment(text);
		std::size_t low = 0, high = text.size(), anchor = 0;
		while (low + 1 < high) {
			const auto length = low + (high - low) / 2;
			const auto pos = actual.find(fragment.substr(0, length));
			if (pos == std::string_view::npos) {
				high = length;
			} else {
				low = length;
				anchor = pos;
			}
		}
		throw std::runtime_error(location(check, defined) +
			std::format("Missing fragment: {}\n  Actual excerpt: {}", comparison::preview(text, low),
				comparison::preview(actual, anchor + low)));
	}

	bool ExpectedText::absentFrom(std::string_view actual, std::source_location check) const {
		const auto pos = actual.find(text);
		if (pos == std::string_view::npos) { return true; }
		throw std::runtime_error(location(check, defined) +
			std::format("Unexpected fragment at byte {}: {}\n  Actual excerpt: {}", pos,
				comparison::preview(text), comparison::preview(actual, pos)));
	}

	bool ExpectedText::matchesSuffix(std::string_view actual, std::source_location check) const {
		if (actual.ends_with(text)) { return true; }
		// Align the final report with the preceding scan line even if its length changed.
		const auto end = actual.find_last_not_of('\n');
		const auto preceding = actual.rfind("Scanning directory ", end);
		if (preceding != std::string_view::npos) {
			const auto newline = actual.find('\n', preceding);
			if (newline != std::string_view::npos) { actual.remove_prefix(newline); }
		}
		return matches(actual, check);
	}

	/** @brief Check group boundaries and completion status in normalized verbose output. */
	void checkSummary(const std::string& out, int ok, int failed, int skipped, std::string_view operation) {
		const auto action = operation == "Conversion" ? "c2iso"s : (operation == "Mount" ? "mount"s : "umount"s);
		const auto status = !failed ? (!ok && skipped ? "SKIPPED" : "COMPLETED") :
			(!ok && !skipped ? "FAILED" : "PARTIAL");
		CHECK(ExpectedText("Status: " + action + " → " + status).presentIn(out));
		CHECK(ExpectedText(std::format("\n{} summary:\n", operation)).presentIn(out));
		CHECK(ExpectedText(std::format("\n Successful: {}\n", ok)).presentIn(out));
		CHECK(ExpectedText(std::format("\n Failed:     {}\n", failed)).presentIn(out));
		if (operation != "Unmount") {
			CHECK(ExpectedText(std::format("\n Skipped:    {}\n", skipped)).presentIn(out));
		}
		CHECK(ExpectedText("Display verbose output?").absentFrom(out));
		CHECK(ExpectedText("Verbose? (y/n):").absentFrom(out));
		std::istringstream input(out);
		std::string previous;
		int blanks = 0;
		for (std::string line; std::getline(input, line);) {
			CHECK(line != action + ":");
			for (auto symbol : {"✓ ", "– ", "✗ "}) {
				const auto prefix = symbol + action + ": ";
				if (line.starts_with(prefix)) {
					if (!previous.empty()) { CHECK_EQ(blanks, static_cast<int>(previous != prefix)); }
					previous = prefix;
				}
			}
			blanks = line.empty() ? blanks + 1 : 0;
		}
	}

	bool hasRecord(const std::string& out, std::string_view prefix, std::string_view detail, std::string_view extra,
		std::source_location check) {
		std::string closest;
		int best = -1;
		std::istringstream input(out);
		for (std::string line; std::getline(input, line);) {
			const int score = line.contains(prefix) + line.contains(detail) + line.contains(extra);
			if (score == 3) { return true; }
			if (score > best) {
				best = score;
				closest = line;
			}
		}
		throw std::runtime_error(location(check, check) + std::format(
			"Expected on one line: {} and {}{}\n  Closest line: {}", comparison::preview(prefix),
			comparison::preview(detail), extra.empty() ? "" : " and " + comparison::preview(extra),
			comparison::preview(closest)));
	}

	bool Result::expectQuiet(std::source_location check) const {
		comparison::equal(rawOut, std::string_view{}, "expected empty stdout", check);
		comparison::equal(rawErr, std::string_view{}, "expected empty stderr", check);
		return true;
	}

	/** @brief Exercise a nested assertion and both raw diagnostic streams. */
	static void failProbe(const Result& result, int& line) {
		line = __LINE__ + 1;
		CHECK(result.quiet());
	}

	static void testExpectedText() {
		const auto definition = __LINE__ + 1;
		const ExpectedText expected("\n\nReport\n");
		CHECK(expected.matches("\n\nReport\n"));
		CHECK(expected.matchesSuffix("scan\n\nReport\n"));
		std::string reason;
		const auto assertion = __LINE__ + 2;
		try {
			CHECK(expected.matchesSuffix("Scanning directory /tmp...\nReport\n"));
		} catch (const std::runtime_error& error) {
			reason = error.what();
		}
		const auto report = failureReport("example", reason, "command.cpp", std::source_location::current());
		CHECK(report.starts_with(std::format("FAIL: example\n\n  Assertion:       {}:{}\n"
			"  Expected format: {}:{}\n  Implementation:  command.cpp\n  CLI invocation:  ",
			__FILE__, assertion, __FILE__, definition)));
		CHECK(report.ends_with("\n\n  Output mismatch at byte 1 (zero-based)\n\n"
			"  Expected (9 bytes):\n    \"\\n\\nReport\\n\"\n\n  Actual (8 bytes):\n    \"\\nReport\\n\"\n"));
		CHECK(reason.starts_with(std::format("{}:{}:", __FILE__, assertion)));
		CHECK(reason.contains(std::format("Expected format: {}:{}", __FILE__, definition)));
		CHECK(reason.contains("Output mismatch at byte 1 "));
		CHECK(reason.contains(R"("\n\nReport\n")"));
		CHECK(reason.contains(R"("\nReport\n")"));
	}

	/** @brief Exercise failure messages without running a subprocess. */
	static void testComparisons() {
		const auto failure = [](auto check) -> std::string {
			try {
				check();
			} catch (const std::runtime_error& error) {
				return error.what();
			}
			throw std::runtime_error("comparison unexpectedly passed");
		};
		CHECK(failureReport("native", "case.cpp:9: x > 0") == "FAIL: native\n\n  Assertion:       case.cpp:9\n\n  x > 0\n");
		CHECK(failureReport("setup", "error: missing") == "FAIL: setup\n\n  error: missing\n");
		int calls = 0;
		const auto number = failure([&] { CHECK_EQ(++calls, 2); });
		CHECK(calls == 1);
		CHECK(number.contains("Expected: 2\n  Actual: 1"));
		const auto bytes = failure([] { CHECK_EQ("a\0b"s, "a\0c"s); });
		CHECK(bytes.contains("Output mismatch at byte 2 ") && bytes.contains("\\x00"));
		const auto rows = failure([] { CHECK_EQ(Args{"one"}, Args{"one", "two"}); });
		CHECK(rows.contains("First differing index 1") && rows.contains("Missing: \"two\""));
		const ExpectedText part("word");
		CHECK(part.matchesPrefix("words") && part.presentIn("a word") && part.absentFrom("other"));
		CHECK(failure([&] { part.matchesPrefix("work"); }).contains("Output mismatch at byte 3 "));
		CHECK(failure([&] { part.presentIn("a work"); }).contains("Missing fragment: \"word\""));
		CHECK(failure([&] { part.absentFrom("a word"); }).contains("Unexpected fragment at byte 2"));
		CHECK(failure([] { hasRecord("a\nb", "a", "b"); }).contains("Expected on one line"));
		Result result;
		result.rawErr = "\t";
		CHECK(failure([&] { result.expectQuiet(); }).contains("expected empty stderr"));
	}

	void testDiagnostics() {
		testComparisons();
		testExpectedText();
		Result control;
		control.rawOut = "\033[?25lA\033[1;2 B\033[mB\033[31";
		control.rawErr = "\033[ 1m\033[2K\r\n";
		control.normalize();
		CHECK_EQ(control.out, "AB\033[31");
		CHECK_EQ(control.err, "\033[ 1m\n\n");
		Runner probe;
		for (auto [action, file] : {std::pair{"import", "import"}, {"mount", "mount"}, {"umount", "umount"},
			{"unmount", "umount"}, {"c2iso", "convert"}, {"w2usb", "write"}}) {
			probe.begin("probe", action, std::source_location::current());
			CHECK(probe.implementation == "ops/"s + file + ".cpp");
		}
		probe.begin("CLI parser: invalid", "import", std::source_location::current());
		CHECK(probe.implementation == "automation.cpp");
		probe.begin("version", "--version", std::source_location::current());
		CHECK(probe.implementation == "automation.cpp");
		const auto caller = std::source_location::current();
		probe.begin("probe", "import", caller);
		probe.result.rawOut = "\033[31moutput\033[0m\r";
		probe.result.rawErr = "\1warning\2\n";
		probe.result.normalize();
		CHECK(probe.result.out == "output\n" && probe.result.err == "warning\n");
		std::string report;
		int line = 0;
		try {
			failProbe(probe.result, line);
		} catch (const std::runtime_error& error) {
			report = probe.report(error.what());
		}
		CHECK(report.starts_with(std::format("FAIL: probe\n\n  Assertion:       {}:{}\n", __FILE__, line)));
		CHECK(report.contains(std::format("  CLI invocation:  {}:{}\n\n  result.quiet()\n", caller.file_name(), caller.line())));
		CHECK(report.contains("  Implementation:  src/frontend/cli/ops/import.cpp\n"));
		CHECK(report.contains("--- stdout ---\n" + probe.result.rawOut));
		CHECK(report.contains("--- stderr ---\n" + probe.result.rawErr));
		std::cout << "PASS: CLI failure diagnostics\n";
	}
} // namespace isocmd_tests::cli
