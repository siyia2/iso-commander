// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdlib.h>
#include "runner.h"

namespace isocmd_tests::cli {
	static void noIso(const fs::path& dir) {
		for (const auto& entry : fs::recursive_directory_iterator(dir)) {
			CHECK(entry.path().extension() != ".iso");
		}
	}

	/** @brief Explicit members and a directory select one descriptor and publish one ISO. */
	static void testSplitSelection(Runner& cli) {
		fs::create_directory("multifile");
		std::string data(24 * 2048, '\0');
		const auto pvd = 16 * 2048;
		data.replace(pvd, 7, "\1CD001\1");
		data[pvd + 80] = data[pvd + 87] = 24;
		data[pvd + 129] = data[pvd + 130] = 8;
		std::string root(34, '\0');
		root[0] = 34;
		root[2] = root[9] = 20;
		root[11] = root[16] = 8;
		root[25] = 2;
		root[32] = 1;
		data.replace(pvd + 156, root.size(), root);
		data.replace(17 * 2048, 7, "\xff" "CD001\1");
		data.replace(20 * 2048, root.size(), root);
		writeFile("multifile/one.bin", data);
		writeFile("multifile/two.bin", std::string(2352, 'a'));
		writeFile("multifile/disc.cue", "FILE one.bin BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n"
			"FILE two.bin BINARY\nTRACK 02 AUDIO\nINDEX 01 00:00:00\n");
		cli.run("c2iso: split CUE", 0, {"c2iso", "--bin", absoluteName("multifile"),
			absoluteName("multifile/two.bin"), absoluteName("multifile/disc.cue")});
		checkSummary(cli.result.out, 1, 0);
		CHECK(ExpectedText("").matches(cli.result.rawErr));
		CHECK_EQ(readFile("multifile/disc_cue.iso"), data);
		CHECK(!fs::exists("multifile/one_bin.iso") && !fs::exists("multifile/two_bin.iso"));
	}

	static void testSelection(Runner& cli) {
		const auto& r = cli.result;
		const auto sample = absoluteName("images/nested/sample.img");

		cli.run("c2iso: selected extensions, depth and duplicate flags", 0,
			{"c2iso", "--silent", "--bin", "--bin", "-d0", absoluteName("selected")});
		CHECK(ExpectedText("").matches(r.rawOut));
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK_EQ(readFile("selected/one_BIN.iso"), readFile("expected.iso"));
		CHECK(!fs::exists("selected/nested/two_img.iso"));
		CHECK(!fs::exists("selected/surface_img.iso"));
		CHECK_EQ(readFile("selected/four_bin.iso"), readFile("expected.iso"));
		CHECK(fs::remove("selected/four_bin.iso"));
		CHECK(!fs::exists("selected/three_ccd.iso"));

		cli.run("c2iso: IMG selection and explicit excluded operand", 0,
			{"c2iso", "--img", "--silent", absoluteName("selected"), absoluteName("selected/broken.nrg")});
		CHECK(ExpectedText("").matches(r.rawOut));
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK_EQ(readFile("selected/nested/two_img.iso"), readFile("expected.iso"));
		CHECK_EQ(readFile("selected/surface_img.iso"), readFile("expected.iso"));
		CHECK(!fs::exists("selected/three_ccd.iso"));
		CHECK(!fs::exists("selected/four_bin.iso"));
		CHECK(!fs::exists("selected/broken_nrg.iso"));
		CHECK(std::ranges::contains(sortedRows(database()), absoluteName("selected/nested/two_img.iso")));

		cli.run("c2iso: overlapping explicit and scanned inputs", 0,
			{"c2iso", "--bin", "--silent", absoluteName("selected/four.bin"), absoluteName("selected")});
		CHECK(ExpectedText("").matches(r.rawOut));
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK_EQ(readFile("selected/four_bin.iso"), readFile("expected.iso"));
		CHECK(fs::remove("selected/four_bin.iso"));

		cli.run("c2iso: combined BIN and IMG flags", 0,
			{"c2iso", "--bin", "--img", "--silent", absoluteName("selected/four.bin"), absoluteName("selected/surface.img")});
		CHECK(ExpectedText("").matches(r.rawOut));
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK_EQ(readFile("selected/four_bin.iso"), readFile("expected.iso"));
		CHECK_EQ(readFile("selected/surface_img.iso"), readFile("expected.iso"));

		cli.run("c2iso: filtered explicit file spacing", 0, {"c2iso", "--mdf", sample});
		CHECK_EQ(r.out, "\nNo convertible image files found.\n\n");
		CHECK(ExpectedText("").matches(r.rawErr));

		cli.run("c2iso: no matching format", 0, {"c2iso", "--mdf", absoluteName("selected")});
		CHECK(ExpectedText("No convertible image files found.").presentIn(r.out));
		CHECK(ExpectedText("").matches(r.rawErr));

		cli.run("c2iso: unfiltered directory ignores CCD", 0, {"c2iso", absoluteName("descriptor-only")});
		CHECK(ExpectedText("No convertible image files found.").presentIn(r.out));
		CHECK(ExpectedText("").matches(r.rawErr));

		cli.run("c2iso: explicit CCD rejected", 1, {"c2iso", absoluteName("descriptor-only/raw.CCD")});
		CHECK(ExpectedText("is not a supported image").presentIn(r.err));
		noIso("descriptor-only");
	}

	static void testRestricted(Runner& cli) {
		const auto& r = cli.result;
		if (posix::geteuid() == 0) { return; }
		fs::create_directories("restricted/readable/nested");
		for (auto dir : {"restricted/blocked-a", "restricted/blocked-b"}) {
			fs::create_directory(dir);
			fs::permissions(dir, fs::perms::none);
		}
		const auto sample = absoluteName("images/nested/sample.img");

		cli.run("c2iso: one error for repeated failed root", 1, {"c2iso", "restricted", "restricted/."});
		CHECK(ExpectedText("Error traversing path: " + absoluteName("restricted") + " - ").presentIn(r.err));
		CHECK(ExpectedText("Permission denied").presentIn(r.err));
		CHECK(ExpectedText("Error scanning directory").absentFrom(r.err));
		CHECK(r.err.find("Error traversing path:") == r.err.rfind("Error traversing path:"));
		fs::copy_file(sample, "restricted/readable/kept.img");
		fs::copy_file(sample, "restricted/readable/nested/deeper.bin");
		fs::create_symlink(sample, "restricted/readable/ignored.img");

		cli.run("c2iso: explicitly requested descendant survives parent failure", 1,
			{"c2iso", "--img", "-d1", "restricted", "restricted/readable"});
		CHECK(ExpectedText("Located 1 image file; Attempting to convert...").presentIn(r.out));
		CHECK(ExpectedText("Error traversing path: " + absoluteName("restricted") + " - ").presentIn(r.err));
		CHECK_EQ(readFile("restricted/readable/kept_img.iso"), readFile("expected.iso"));
		CHECK(!fs::exists("restricted/readable/nested/deeper_bin.iso"));
		CHECK(!fs::exists("restricted/readable/ignored_img.iso"));

		cli.run("c2iso: silent traversal errors preserve failure status", 1,
			{"c2iso", "--silent", "restricted/blocked-a"});
		CHECK(r.expectQuiet());
		for (auto path : {"restricted/blocked-a", "restricted/blocked-b"}) { fs::permissions(path, fs::perms::owner_all); }
	}

	static void testPayload(Runner& cli) {
		const auto& r = cli.result;
		const auto sample = absoluteName("images/nested/sample.img");
		const auto output = absoluteName("images/nested/sample_img.iso");

		cli.run("c2iso: reject empty and short sectors and leading end markers", 1,
			{"c2iso", absoluteName("no-payload")});
		checkSummary(r.out, 0, 4);
		CHECK(ExpectedText("").matches(r.rawErr));
		noIso("no-payload");
		CHECK(!fs::exists(database()) || fs::file_size(database()) == 0);

		cli.run("c2iso: no paths", 0, {"c2iso"});
		CHECK_EQ(r.out, "\nNo files to c2iso.\n\n");
		CHECK(ExpectedText("").matches(r.rawErr));

		cli.run("c2iso: empty directory", 0, {"c2iso", absoluteName("empty")});
		CHECK(ExpectedText("Scanning directory ").presentIn(r.out));
		CHECK(ExpectedText("(max depth: unlimited)...").presentIn(r.out));
		CHECK(ExpectedText("No convertible image files found.").presentIn(r.out));
		CHECK(ExpectedText("").matches(r.rawErr));

		cli.run("c2iso: surface scan", 0, {"c2iso", "-d0", absoluteName("images")});
		CHECK(ExpectedText("(surface scan)...").presentIn(r.out));
		CHECK(ExpectedText("No convertible image files found.").presentIn(r.out));
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK(!fs::exists(output));

		cli.run("c2iso: verbose success and depth 1", 0, {"c2iso", "-d1", absoluteName("images")});
		CHECK(ExpectedText("(max depth: 1)...").presentIn(r.out));
		CHECK(ExpectedText("Located 1 image file; Attempting to convert...").presentIn(r.out));
		CHECK(ExpectedText("✓ c2iso: " + output + ": IMG → ISO").presentIn(r.out));
		checkSummary(r.out, 1, 0);
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK_EQ(readFile(output), readFile("expected.iso"));
		CHECK(std::ranges::contains(sortedRows(database()), output));
		writeFile(output, "keep-existing-output");
		writeFile(database(), "");

		cli.run("c2iso: verbose existing output skip", 0, {"c2iso", sample});
		CHECK(hasRecord(r.out, "– c2iso: ", "sample.img: ISOalrExists"));
		CHECK(ExpectedText("IMG → ISO").absentFrom(r.out));
		checkSummary(r.out, 0, 0, 1);
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK(ExpectedText("] 100% (0/1)").presentIn(r.out));
		CHECK(ExpectedText("Processed: 0.00 B / ").presentIn(r.out));
		CHECK_EQ(readFile(output), "keep-existing-output");
		CHECK(std::ranges::contains(sortedRows(database()), output));
		writeFile(database(), "");

		cli.run("c2iso: mixed skip and failure", 1, {"c2iso", sample, absoluteName("broken.img")});
		checkSummary(r.out, 0, 1, 1);
		CHECK(ExpectedText("] 100% (0/2)").presentIn(r.out));
		CHECK(hasRecord(r.out, "– c2iso: ", "sample.img: ISOalrExists"));
		CHECK(hasRecord(r.out, "✗ c2iso: ", "broken.img: Failed"));
		CHECK(!fs::exists("broken_img.iso"));
		CHECK_EQ(sortedRows(database()), Args{output});
	}

	static void testMixed(Runner& cli) {
		const auto& r = cli.result;
		const auto sample = absoluteName("images/nested/sample.img");
		const auto output = absoluteName("images/nested/sample_img.iso");
		fs::copy_file(sample, "other.img");

		cli.run("c2iso: mixed success and skip", 0, {"c2iso", sample, absoluteName("other.img")});
		checkSummary(r.out, 1, 0, 1);
		CHECK(ExpectedText("] 100% (1/2)").presentIn(r.out));
		CHECK_EQ(readFile("other_img.iso"), readFile("expected.iso"));
		CHECK(fs::remove("other_img.iso"));

		cli.run("c2iso: mixed success, skip and failure", 1,
			{"c2iso", sample, absoluteName("other.img"), absoluteName("broken.img")});
		checkSummary(r.out, 1, 1, 1);
		CHECK(ExpectedText("] 100% (1/3)").presentIn(r.out));
		CHECK_EQ(readFile("other_img.iso"), readFile("expected.iso"));
		CHECK(!fs::exists("broken_img.iso"));
		CHECK_EQ(readFile(output), "keep-existing-output");
		CHECK(fs::remove(output));
		CHECK(fs::remove("other.img"));
		CHECK(fs::remove("other_img.iso"));

		cli.run("c2iso: repeated invalid input paths", 1,
			{"c2iso", absoluteName("missing.img"), absoluteName("unsupported.txt"),
				absoluteName("missing.img"), absoluteName("not-image"), absoluteName("unsupported.txt"), absoluteName("not-image")});
		CHECK_EQ(r.err, "\nWarning: '" + absoluteName("missing.img") + "' does not exist, skipping.\nWarning: '" +
			absoluteName("unsupported.txt") + "' is not a supported image (bin/img/mdf/nrg/daa/gbi/uif/b5i/bwi/cdi/pdi), skipping.\nWarning: '" +
			absoluteName("not-image") + "' is not a valid file or directory, skipping.");
		CHECK(ExpectedText("No convertible image files found.").presentIn(r.out));
		CHECK(ExpectedText("Conversion summary:").absentFrom(r.out));

		cli.run("c2iso: silent repeated invalid paths", 1,
			{"c2iso", "--silent", absoluteName("missing.img"), absoluteName("missing.img")});
		CHECK(r.expectQuiet());

		cli.run("c2iso: backend failure and partial-output cleanup", 1, {"c2iso", absoluteName("broken.img")});
		CHECK(hasRecord(r.out, "✗ c2iso: ", "broken.img: Failed"));
		checkSummary(r.out, 0, 1);
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK(!fs::exists("broken_img.iso"));

		cli.run("c2iso: mixed backend success and failure", 1, {"c2iso", sample, absoluteName("broken.img")});
		CHECK(ExpectedText("Located 2 image files; Attempting to convert...").presentIn(r.out));
		CHECK(ExpectedText("✓ c2iso: " + output + ": IMG → ISO").presentIn(r.out));
		CHECK(hasRecord(r.out, "✗ c2iso: ", "broken.img: Failed"));
		checkSummary(r.out, 1, 1);
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK_EQ(readFile(output), readFile("expected.iso"));
		CHECK(!fs::exists("broken_img.iso"));
		CHECK(fs::remove(output));

		cli.run("c2iso: mixed validation error and success", 1, {"c2iso", absoluteName("missing.img"), sample});
		CHECK(ExpectedText("does not exist, skipping.").presentIn(r.err));
		CHECK(ExpectedText("✓ c2iso: " + output + ": IMG → ISO").presentIn(r.out));
		checkSummary(r.out, 1, 0);
		CHECK_EQ(readFile(output), readFile("expected.iso"));
		CHECK(fs::remove(output));
	}

	static void testSilent(Runner& cli) {
		const auto& r = cli.result;
		const auto sample = absoluteName("images/nested/sample.img");
		const auto output = absoluteName("images/nested/sample_img.iso");
		fs::create_symlink("nested", "images/alias");
		fs::create_symlink(absoluteName("broken.img"), "images/ignored.img");
		fs::create_symlink(sample, "linked.img");
		cli.run("c2iso: reject explicitly named image link", 1, {"c2iso", "linked.img"});
		CHECK(ExpectedText("is a symbolic link, skipping.").presentIn(r.err));
		CHECK(!fs::exists(output) && !fs::exists("linked_img.iso"));
		cli.run("c2iso: accept explicit directory link", 0, {"c2iso", "--silent", "images/alias"});
		CHECK(r.expectQuiet());
		CHECK_EQ(readFile(output), readFile("expected.iso"));
		CHECK(fs::remove(output));

		cli.run("c2iso: negative depth, symlink exclusion and deduplication", 0,
			{"c2iso", "-d-1", absoluteName("images"), sample, sample});
		CHECK(ExpectedText("Warning: Negative depth; using unlimited depth.").presentIn(r.err));
		CHECK(ExpectedText("(max depth: unlimited)...").presentIn(r.out));
		CHECK(ExpectedText("Located 1 image file; Attempting to convert...").presentIn(r.out));
		checkSummary(r.out, 1, 0);
		CHECK_EQ(readFile(output), readFile("expected.iso"));
		CHECK(!fs::exists("images/ignored_img.iso"));
		CHECK(fs::remove(output));

		cli.run("c2iso: silent no paths", 0, {"c2iso", "--silent"});
		CHECK(r.expectQuiet());

		cli.run("c2iso: silent surface scan", 0, {"c2iso", "--silent", "-d0", absoluteName("images")});
		CHECK(r.expectQuiet());
		CHECK(!fs::exists(output));

		cli.run("c2iso: silent depth 1 success", 0, {"c2iso", "--silent", "-d1", absoluteName("images")});
		CHECK(r.expectQuiet());
		CHECK_EQ(readFile(output), readFile("expected.iso"));
		CHECK(fs::remove(output));

		cli.run("c2iso: silent negative depth and success", 0,
			{"c2iso", "--silent", "-d-1", absoluteName("images")});
		CHECK(r.expectQuiet());
		CHECK_EQ(readFile(output), readFile("expected.iso"));
		CHECK(fs::remove(output));

		cli.run("c2iso: negative depth before silent and success", 0,
			{"c2iso", "-d-1", "--silent", absoluteName("images")});
		CHECK(r.expectQuiet());
		CHECK_EQ(readFile(output), readFile("expected.iso"));
		writeFile(output, "keep-existing-output");
		writeFile(database(), "");

		cli.run("c2iso: silent existing output", 0, {"c2iso", "--silent", sample});
		CHECK(r.expectQuiet());
		CHECK_EQ(readFile(output), "keep-existing-output");
		CHECK(std::ranges::contains(sortedRows(database()), output));
		CHECK(fs::remove(output));

		cli.run("c2iso: silent mixed validation and success", 1,
			{"c2iso", "--silent", absoluteName("missing.img"), sample});
		CHECK(r.expectQuiet());
		CHECK_EQ(readFile(output), readFile("expected.iso"));

		cli.run("c2iso: silent backend failure", 1, {"c2iso", "--silent", absoluteName("broken.img")});
		CHECK(r.expectQuiet());
		CHECK(!fs::exists("broken_img.iso"));
	}

	static void testLayouts(Runner& cli) {
		const auto& r = cli.result;
		for (auto layout : {"data2352", "data2448", "audio2448"}) {
			for (int count : {20, 127, 128, 129, 259}) {
				const auto base = absoluteName(std::format("mdf-images/{}-{}", layout, count));
				cli.run("c2iso: " + base, 0, {"c2iso", "--silent", base + ".mdf"});
				CHECK(r.expectQuiet());
				CHECK_EQ(readFile(base + "_mdf.iso"), readFile(base + ".mdf.expected"));
				CHECK(std::ranges::contains(sortedRows(database()), base + "_mdf.iso"));
			}
		}

		cli.run("c2iso: UIF", 0, {"c2iso", "--silent", absoluteName("uif-images")});
		CHECK(r.expectQuiet());
		CHECK_EQ(readFile("sector-a"), readFile("uif-images/sample_UIF.iso"));
		cli.run("c2iso: legacy discovery", 0, {"c2iso", "--silent", absoluteName("legacy-images")});
		CHECK(r.expectQuiet());
		for (auto name : {"sample_CDI", "sample-bwi_BWI", "sample-b5i_B5I", "sample-pdi_PDI"}) {
			CHECK_EQ(readFile("legacy-images/"s + name + ".iso"), readFile("legacy-expected.iso"));
		}
		cli.run("c2iso: raw batches", 0, {"c2iso", "--silent", absoluteName("batch-images")});
		CHECK(r.expectQuiet());
		for (auto ext : {"b5i", "bwi", "cdi", "pdi"}) {
			CHECK_EQ(readFile("batch-images/raw_"s + ext + ".iso"), readFile("batch.iso"));
		}
		cli.run("c2iso: CDI trailer", 0, {"c2iso", "--silent", absoluteName("trailing.CDI")});
		CHECK(r.expectQuiet());
		CHECK_EQ(readFile("trailing_CDI.iso"), readFile("legacy-expected.iso"));
		cli.run("c2iso: truncated CDI", 1, {"c2iso", "--silent", absoluteName("truncated.CDI")});
		CHECK(r.expectQuiet());
		CHECK(!fs::exists("truncated_CDI.iso"));

		cli.run("c2iso: malformed companion", 1, {"c2iso", "--silent", absoluteName("same.name/game.img")});
		CHECK(r.expectQuiet());
		CHECK(!fs::exists("same.name/game_img.iso"));
		CHECK(fs::remove("same.name/game.ccd"));
		cli.run("c2iso: same basename", 0, {"c2iso", absoluteName("same.name")});
		checkSummary(r.out, 3, 0);
		CHECK(ExpectedText("").matches(r.rawErr));
		for (auto ext : {"bin", "img", "IMG"}) {
			CHECK_EQ(readFile("same.name/game_"s + ext + ".iso"), readFile("expected.iso"));
		}
		CHECK(!fs::exists("same.name/game_ccd.iso"));
		CHECK_EQ(readFile("same.name/game.iso"), "keep old ISO");
	}

	void testConversion(Runner& cli) {
		testSelection(cli);
		testSplitSelection(cli);
		testRestricted(cli);
		fs::remove(database());
		testPayload(cli);
		testMixed(cli);
		testSilent(cli);
		testLayouts(cli);
	}

	/** @brief Exercise independent processes against an existing or fresh database. */
	static void parallelImports(Runner& cli, const fs::path& dir, bool fresh) {
		const auto count = fresh ? 16 : 8;
		fs::create_directory(dir);
		const auto sample = "images/nested/sample.img";
		Args expected;
		if (fresh) {
			for (auto [key, name] : {std::pair{"HOME", "home"}, {"XDG_CONFIG_HOME", "config"},
				{"XDG_DATA_HOME", "data"}, {"XDG_CACHE_HOME", "cache"}}) {
				fs::create_directory(dir / name);
				CHECK(setenv(key, absoluteName(dir / name).c_str(), 1) == 0);
			}
		} else {
			expected = sortedRows(database());
			fs::copy_file(sample, dir / "shared.img");
			fs::copy_file("expected.iso", dir / "shared_img.iso");
			expected.push_back(absoluteName(dir / "shared_img.iso"));
		}
		for (int i = 1; i <= count; ++i) {
			fs::copy_file(sample, dir / std::format("{}.img", i));
			expected.push_back(absoluteName(dir / std::format("{}_img.iso", i)));
		}
		std::vector<std::future<Result>> jobs;
		for (int i = 1; i <= count; ++i) {
			Args args{"c2iso", "--silent", absoluteName(dir / std::format("{}.img", i))};
			if (!fresh) { args.push_back(absoluteName(dir / "shared.img")); }
			jobs.push_back(std::async(std::launch::async, [&cli, args] { return cli.capture(args); }));
		}
		for (int i = 1; i <= count; ++i) {
			cli.invocation = std::source_location::current();
			cli.label = std::format("c2iso: concurrent registration {}/{}", dir.string(), i);
			cli.result = jobs[i - 1].get();
			cli.verify(0, cli.invocation);
			CHECK(cli.result.expectQuiet());
			CHECK_EQ(readFile(dir / std::format("{}_img.iso", i)), readFile("expected.iso"));
		}
		std::ranges::sort(expected);
		CHECK_EQ(sortedRows(database()), expected);
		if (!fresh) { CHECK(fs::is_regular_file(database().string() + ".lock")); }
	}

	void testRegistration(Runner& cli) {
		const auto& r = cli.result;
		const auto dir = absoluteName("database; imports");
		auto expected = sortedRows(database());
		cli.run("c2iso: success, skip and failure", 1, {"c2iso", "--silent", dir});
		CHECK(r.expectQuiet());
		CHECK_EQ(readFile(dir + "/new_img.iso"), readFile("expected.iso"));
		CHECK(!fs::exists(dir + "/broken_img.iso"));
		expected.push_back(dir + "/new_img.iso");
		expected.push_back(dir + "/skip_img.iso");
		std::ranges::sort(expected);
		CHECK_EQ(sortedRows(database()), expected);

		fs::remove(dir + "/new_img.iso");
		cli.run("c2iso: reconversion", 0, {"c2iso", dir + "/new.img"});
		checkSummary(r.out, 1, 0);
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK_EQ(sortedRows(database()), expected);
		cli.run("c2iso: skip and failure", 1, {"c2iso", "--silent", dir});
		CHECK(r.expectQuiet());
		CHECK_EQ(sortedRows(database()), expected);
		fs::copy_file("images/nested/sample.img", dir + "/validation.img");
		cli.run("c2iso: validation error", 1, {"c2iso", "--silent", dir + "/missing.img", dir + "/validation.img"});
		CHECK(r.expectQuiet());
		expected.push_back(dir + "/validation_img.iso");
		std::ranges::sort(expected);
		CHECK_EQ(sortedRows(database()), expected);
		parallelImports(cli, "parallel", false);
		for (int round = 1; round <= 3; ++round) {
			parallelImports(cli, std::format("fresh-{}", round), true);
		}
	}
} // namespace isocmd_tests::cli
