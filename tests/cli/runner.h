// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../common/testHarness.h"

namespace isocmd_tests::cli {
	using Args = std::vector<std::string>;
	using namespace std::string_literals;

	/** @brief Track the source of expected text separately from the assertion. */
	struct ExpectedText {
		std::string text;
		std::source_location defined;

		explicit ExpectedText(std::string value, std::source_location source = std::source_location::current())
			: text(std::move(value)), defined(source) {}

		bool matches(std::string_view actual, std::source_location check = std::source_location::current()) const;
		bool matchesPrefix(std::string_view actual, std::source_location check = std::source_location::current()) const;
		bool presentIn(std::string_view actual, std::source_location check = std::source_location::current()) const;
		bool absentFrom(std::string_view actual, std::source_location check = std::source_location::current()) const;
		bool matchesSuffix(std::string_view actual, std::source_location check = std::source_location::current()) const;
	};

	/** @brief Keep raw bytes for diagnostics and normalized streams for assertions. */
	struct Result {
		int status = -1;
		std::string rawOut, rawErr, out, err;

		void normalize();
		bool quiet() const { return rawOut.empty() && rawErr.empty(); }
		bool expectQuiet(std::source_location check = std::source_location::current()) const;
	};

	/** @brief Execute the installed-style CLI without invoking a shell. */
	struct Runner {
		std::string app;
		std::string label;
		std::string implementation;
		std::source_location invocation;
		Result result;
		std::size_t passed = 0;

		std::string report(std::string_view reason) const;
		void begin(std::string name, std::string_view action, std::source_location where);
		Result capture(const Args& args) const;
		void run(std::string name, int expected, Args args,
			std::source_location where = std::source_location::current());
		void verify(int expected, std::source_location where);
	};

	inline std::string absoluteName(const fs::path& path) { return fs::absolute(path).string(); }

	inline fs::path database() {
		return fs::path(std::getenv("HOME")) / ".local/share/isocmd/database/iso_commander_database.txt";
	}

	/** @brief Preserve duplicate rows when comparing the database independently of order. */
	inline Args sortedRows(const fs::path& path) {
		std::istringstream input(readFile(path));
		Args rows;
		for (std::string line; std::getline(input, line);) {
			rows.push_back(line);
		}
		std::ranges::sort(rows);
		return rows;
	}

	void testDiagnostics();
	void testPrivileged(Runner& cli, std::string_view mode);
	void checkWrite(Runner& cli, std::string_view scenario, int status);
	bool hasRecord(const std::string& out, std::string_view prefix, std::string_view detail,
		std::string_view extra = {}, std::source_location check = std::source_location::current());
	void checkSummary(const std::string& out, int ok, int failed, int skipped = 0,
		std::string_view operation = "Conversion");
	void testArguments(Runner& cli);
	void testImports(Runner& cli);
	void testConversion(Runner& cli);
	void testRegistration(Runner& cli);
} // namespace isocmd_tests::cli
