// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdlib.h>
#include "runner.h"

namespace isocmd_tests::cli {
	static ExpectedText summary(int found, int added) {
		return ExpectedText(std::format("\n\nImportISO summary:\n Found:  {}\n New:    {}\n\n", found, added));
	}

	static void testBlockedRoots(Runner& cli) {
		if (posix::geteuid() == 0) { return; }
		const auto& r = cli.result;
		for (auto path : {"restricted/blocked-a", "restricted/blocked-b"}) {
			fs::create_directories(path);
			fs::permissions(path, fs::perms::none);
		}
		fs::create_directory("restricted/readable");
		writeFile("restricted/readable/kept.iso", "");
		cli.run("import: explicit descendant", 1, {"import", "restricted", "restricted/.", "restricted/readable"});
		CHECK(summary(1, 1).matchesSuffix(r.out));
		CHECK(ExpectedText("\n\nError traversing path: " + absoluteName("restricted") + " - ").matchesPrefix(r.err));
		CHECK(ExpectedText("Permission denied").presentIn(r.err));
		CHECK(ExpectedText("Error scanning directory").absentFrom(r.err));
		CHECK(r.err.find("Error traversing path:", 3) == std::string::npos);
		CHECK(std::ranges::contains(sortedRows(database()), absoluteName("restricted/readable/kept.iso")));

		const auto path = absoluteName("restricted/blocked-a");
		const ExpectedText scan("\nScanning directory " + path + " (max depth: unlimited)...");
		const ExpectedText error("\n\nError traversing path: " + path + " - ");
		cli.run("import: traversal failure", 1, {"import", path});
		CHECK(scan.matchesPrefix(r.out) && summary(0, 0).matches(std::string_view(r.out).substr(scan.text.size())));
		CHECK(error.matchesPrefix(r.err));
		CHECK(!r.err.ends_with('\n'));

		cli.run("import: warning before traversal error", 1, {"import", path, "asd"});
		CHECK(scan.matchesPrefix(r.out) && summary(0, 0).matches(std::string_view(r.out).substr(scan.text.size())));
		CHECK(ExpectedText("\nWarning: 'asd' does not exist, skipping.\n" + error.text).matchesPrefix(r.err));
		cli.run("import: silent traversal failure", 1, {"import", "--silent", "restricted"});
		CHECK(r.expectQuiet());
		for (auto dir : {"restricted/blocked-a", "restricted/blocked-b"}) {
			fs::permissions(dir, fs::perms::owner_all);
		}
	}

	static void testInvalidOperands(Runner& cli) {
		const auto& r = cli.result;
		cli.run("import: missing arguments", 1, {"import", "--silent"});
		CHECK(ExpectedText("Error:").presentIn(r.err) && ExpectedText("import requires at least one path.").presentIn(r.err));
		CHECK(ExpectedText("Warning:").absentFrom(r.err) && ExpectedText("").matches(r.rawOut));
		cli.run("CLI parser: misplaced import depth", 1, {"import", "images", "-d0"});
		CHECK(ExpectedText("Error:").presentIn(r.err) && ExpectedText("Option '-d0' must precede all paths.").presentIn(r.err));
		CHECK(ExpectedText("Warning:").absentFrom(r.err) && ExpectedText("").matches(r.rawOut));

		const ExpectedText warning("\nWarning: 'missing.iso' does not exist, skipping.");
		cli.run("import: invalid operand", 1, {"import", "missing.iso"});
		CHECK(summary(0, 0).matches(r.out));
		CHECK(warning.matches(r.err));
		cli.run("import: consecutive warnings", 1, {"import", "missing.iso", "other.iso"});
		CHECK(summary(0, 0).matches(r.out));
		CHECK(ExpectedText(warning.text + "\nWarning: 'other.iso' does not exist, skipping.").matches(r.err));
	}

	static void testDatabaseErrors(Runner& cli) {
		const auto& r = cli.result;
		fs::create_directory("batch");
		for (int i = 1; i <= 124; ++i) {
			writeFile(std::format("batch/{}.iso", i), "");
			if (i == 116) {
				cli.run("import: seed alignment fixture", 0, {"import", "--silent", "batch"});
				CHECK(r.expectQuiet());
			}
		}
		cli.run("import: align counts", 0, {"import", "batch"});
		CHECK(summary(124, 8).matchesSuffix(r.out));
		CHECK(ExpectedText("").matches(r.rawErr));
		const auto original = readFile(database());
		writeFile("two\nlines.iso", "");
		cli.run("import: multiline path", 1, {"import", "--silent", "two\nlines.iso"});
		CHECK(r.expectQuiet());
		CHECK_EQ(readFile(database()), original);
		fs::remove(database());
		fs::create_directory(database());
		cli.run("import: database failure", 1, {"import", "--silent", "valid.iso"});
		CHECK(ExpectedText("").matches(r.rawOut));
		CHECK(ExpectedText("Failed to update the ISO database.").presentIn(r.err));
	}

	void testImports(Runner& cli) {
		const auto& r = cli.result;
		fs::create_directory("import-home");
		CHECK(setenv("HOME", absoluteName("import-home").c_str(), 1) == 0);
		fs::create_directory("import-work");
		fs::current_path("import-work");
		fs::create_directories("images/nested");
		fs::create_directory("empty-dir");
		testInvalidOperands(cli);
		cli.run("import: empty scan", 0, {"import", "empty-dir"});
		CHECK(summary(0, 0).matchesSuffix(r.out));
		CHECK(ExpectedText("").matches(r.rawErr));

		for (auto path : {"images/one image.ISO", "images/nested/two.iso", "images/ignore.bin", "extra.iso"}) {
			writeFile(path, "");
		}
		fs::create_symlink(absoluteName("extra.iso"), "images/link.iso");
		fs::create_symlink("missing", "images/dangling.iso");
		fs::create_symlink("loop.iso", "images/loop.iso");
		cli.run("import: depth, mixed case and duplicates", 0, {"import", "-d0", "images", "images/one image.ISO"});
		CHECK(summary(1, 1).matchesSuffix(r.out));
		CHECK(ExpectedText("").matches(r.rawErr));
		const auto rows = absoluteName("images/one image.ISO") + "\n";
		CHECK_EQ(readFile(database()), rows);
		cli.run("import: repeat scan", 0, {"import", "-d0", "images"});
		CHECK(summary(1, 0).matchesSuffix(r.out));
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK_EQ(readFile(database()), rows);
		fs::remove("images/one image.ISO");
		cli.run("import: explicit file link", 1, {"import", "images/link.iso"});
		CHECK(ExpectedText("is a symbolic link, skipping.").presentIn(r.err));
		CHECK(summary(0, 0).matchesSuffix(r.out));
		CHECK_EQ(readFile(database()), rows);
		cli.run("import: reject links but retain scan matches", 1,
			{"import", "--silent", "images", "images/link.iso", "images/dangling.iso", "images/loop.iso"});
		CHECK(r.expectQuiet());
		CHECK_EQ(sortedRows(database()), Args{absoluteName("images/nested/two.iso"), absoluteName("images/one image.ISO")});
		fs::create_directory_symlink("images/nested", "linked-dir");
		cli.run("import: explicit directory link", 0, {"import", "linked-dir"});
		CHECK(summary(1, 1).matchesSuffix(r.out));
		CHECK(std::ranges::contains(sortedRows(database()), absoluteName("linked-dir/two.iso")));
		CHECK(!fs::exists(database().parent_path() / "iso_commander_path_database.txt"));

		fs::create_directories("limited/child/grandchild");
		writeFile("limited/child/one.iso", "");
		writeFile("limited/child/grandchild/two.iso", "");
		cli.run("import: restart depth", 0, {"import", "-d0", "limited", "limited/child"});
		CHECK(summary(1, 1).matchesSuffix(r.out));
		CHECK(ExpectedText("").matches(r.rawErr));
		testBlockedRoots(cli);
		writeFile("valid.iso", "");
		cli.run("import: partial", 1, {"import", "missing.iso", "valid.iso", "images/ignore.bin"});
		CHECK(ExpectedText("does not exist").presentIn(r.err) && ExpectedText("is not an ISO file").presentIn(r.err));
		CHECK(summary(1, 1).matches(r.out));
		CHECK(std::ranges::contains(sortedRows(database()), absoluteName("valid.iso")));
		testDatabaseErrors(cli);
	}
} // namespace isocmd_tests::cli
