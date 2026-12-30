// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"
#include "../common/isoVolume.h"
#include "terminalSession.h"

namespace isocmd_tests {
	using namespace terminal_detail;


	/** @brief Two inaccessible children end one root with the native iterator diagnostic. */
	static void checkImportDenial(TerminalSession& term, const fs::path& root) {
		for (const auto& name : {"one", "two"}) {
			fs::create_directories(root/name);
			fs::permissions(root/name, fs::perms::none);
		}
		const auto frame = step(term, root.string()+"\n", continuePrompt);
		for (const auto& name : {"one", "two"}) {
			fs::permissions(root/name, fs::perms::owner_all);
		}
		const auto prefix = "Error traversing path: " + root.string() + " - ";
		CHECK(has(frame, prefix) && frame.find(prefix) == frame.rfind(prefix));
		CHECK(has(frame, "cannot increment recursive directory iterator"));
		step(term, "\n", inputPrompt);
	}

	/**
	 * @brief Drive the pseudo-terminal scenario for database import and history.
	 */
	int importWorkflowTest(const char* binary) {
		try {
			const auto home = workflowHome();
			const auto dbDir = home/".local/share/isocmd/database";
			const auto db = dbDir/"iso_commander_database.txt";
			const auto paths = dbDir/"iso_commander_path_database.txt";
			const auto filters = dbDir/"iso_commander_filter_database.txt";
			fs::create_directories(dbDir);
			writeFile(db, ""); writeFile(paths, ""); writeFile(filters, "fixture-filter\n");
			TempDir fixture;
			const auto source = fixture.path/"import-source";
			const auto nested = source/"nested";
			const auto missing = fixture.path/"missing-directory";
			fs::create_directories(nested);
			writeFile(source/"alpha.iso", "alpha");
			writeFile(nested/"beta.ISO", "beta");
			writeFile(source/"ignored.txt", "ignore");
			const std::vector<std::string> expected = {(source/"alpha.iso").string(), (nested/"beta.ISO").string()};
			runMenuWorkflow(binary, [&](TerminalSession& term) {
				step(term, "3\n", inputPrompt);
				expectStep(term, "?\n", returnPrompt, "Cleanup/Display Commands");
				step(term, "\n", inputPrompt);
				expectStep(term, missing.string()+"\n", continuePrompt, "Lack of valid paths");
				CHECK(readFile(db).empty() && readFile(paths).empty());
				step(term, "\n", inputPrompt);
				const auto input = source.string()+";"+nested.string()+";"+missing.string()+"\n";
				auto frame = step(term, input, continuePrompt);
				CHECK(has(frame, "2 ISO imported") && has(frame, "Invalid paths omitted from search:"));
				CHECK(has(frame, missing.string()));
				CHECK(fileLines(db) == expected);
				CHECK(readFile(paths) == source.string()+";"+nested.string()+"\n");
				CHECK(!has(readFile(paths), missing.string()));
				// Repaint the report; must not re-import or duplicate history.
				const auto start = term.output.size(); term.resize(20, 100);
				const auto end = term.waitFor(terminal_sync::pause, start);
				CHECK(has(plain(std::string_view(term.output).substr(start, end-start)), "2 ISO imported"));
				CHECK(fileLines(db) == expected);
				CHECK(readFile(paths) == source.string()+";"+nested.string()+"\n");
				step(term, "\n", inputPrompt);
				// Clearing a recalled path and moving back to the draft removes it
				// when the next valid path search saves history.
				expectStep(term, "\x1b[A\x15\x1b[B"+source.string()+"\n", continuePrompt, "No new ISO found");
				CHECK(fileLines(db) == expected);
				CHECK(readFile(paths) == source.string()+"\n");
				step(term, "\n", inputPrompt);
				// A nonempty edit is retained in place, independently of the new search.
				expectStep(term, "\x1b[A\x15"+nested.string()+"\x1b[B"+source.string()+"\n", continuePrompt, "No new ISO found");
				// History is chronological; fileLines() sorts database entries.
				CHECK(readFile(paths) == nested.string()+"\n"+source.string()+"\n");
				CHECK(fileLines(db) == expected);
				step(term, "\n", inputPrompt);
				frame = step(term, "*stats\n", returnPrompt);
				CHECK(has(frame, "=== ISO Database ===") && has(frame, "Entries: 2"));
				CHECK(has(frame, std::to_string(std::filesystem::file_size(db)) + " B / 1024 KiB ("));
				step(term, "\n", inputPrompt);
				checkImportDenial(term, fixture.path/"denied");
				expectStep(term, "!clr_paths\n", continuePrompt, "FolderPath database cleared successfully.");
				CHECK(readFile(paths).empty() && fileLines(db) == expected);
				CHECK(readFile(filters) == "fixture-filter\n");
				step(term, "\n", inputPrompt);
				expectStep(term, "!clr_filter\n", continuePrompt, "FilterTerm database cleared successfully.");
				CHECK(readFile(filters).empty() && fileLines(db) == expected);
				step(term, "\n", inputPrompt);
				expectStep(term, "!clr\n", continuePrompt, "ISO database cleared successfully.");
				CHECK(readFile(db).empty());
				step(term, "\n", inputPrompt);
				expectStep(term, "!clr_paths\n", continuePrompt, "Error clearing FolderPath database: Already Empty.");
				step(term, "\n", inputPrompt);
				CHECK(fs::remove(filters));
				expectStep(term, "!clr_filter\n", continuePrompt, "Error clearing FilterTerm database: Already Empty.");
				CHECK(!fs::exists(filters));
				step(term, "\n", inputPrompt);
				CHECK(fs::create_directory(filters));
				expectStep(term, "!clr_filter\n", continuePrompt, "Error clearing FilterTerm database: File Inaccessible.");
				CHECK(fs::remove(filters));
				writeFile(filters, "");
				step(term, "\n", inputPrompt);
				expectStep(term, "!clr\n", continuePrompt, "Error clearing ISO database: Already Empty.");
				step(term, "\n", inputPrompt);
				step(term, "\x1b", mainPrompt);
			});
			CHECK(readFile(db).empty() && readFile(paths).empty() && readFile(filters).empty());
			CHECK(readFile(source/"alpha.iso") == "alpha" && readFile(nested/"beta.ISO") == "beta");
			std::cout << "PASS: interactive import, duplicate scan, statistics, history and database cleanup\n";
			return 0;
		} catch (const std::exception& e) {
			std::cerr << isocmd_tests::failureReport("interactive import", terminal_diagnostics::preview(e.what())); return 1;
		}
	}

	namespace {
		/**
		 * @brief Search the fixture directory for legacy disc images.
		 */
		void discoverConversionImages(TerminalSession& term, const fs::path& source) {
			expectStep(term, "2\n", mainPrompt, "Convert2ISO");
			step(term, "1\n", inputPrompt);
			expectStep(term, "ls\n", continuePrompt, "entries to display.");
			step(term, "\n", inputPrompt);
			// Recall the existing import path, then submit a mixed conversion search.
			const auto missing = source/"missing-directory";
			auto frame = step(term, "\x1b[A\x1b[B"+source.string()+";"+missing.string()+"\n", continuePrompt);
			CHECK(has(frame, "Invalid paths omitted from search:"));
			CHECK(has(frame, "3 {.bin/.img} files found"));
			frame = step(term, "\n", selectionPrompt);
			CHECK(has(frame, "alpha.img") && has(frame, "beta.img") && has(frame, "broken.img"));
		}

		/**
		 * @brief Stage images from a filtered view for batch conversion.
		 */
		void stageFilteredConversion(TerminalSession& term) {
			expectStep(term, "1;\n", selectionPrompt, "Pending Indices");
			auto frame = step(term, "clr\n", selectionPrompt);
			CHECK(!has(frame, "Pending Indices"));
			expectStep(term, "1;\n", selectionPrompt, "Pending Indices");
			step(term, "/", filterPrompt);
			const auto start = term.output.size(); term.send("beta");
			frame = queryFrame(term, start, "beta");
			CHECK(has(frame, "beta.img") && !has(frame, "alpha.img"));
			frame = step(term, "\n", selectionPrompt);
			CHECK(has(frame, "beta.img") && !has(frame, "alpha.img"));
		}

		/**
		 * @brief Check the expected ISO outputs after processing the staged images.
		 */
		void checkSuccessfulConversions(TerminalSession& term, const fs::path& source, const std::string& alpha, const std::string& beta) {
			// Execute the staged source index while another image is visible.
			expectStep(term, "P", inputPrompt, "COMPLETED");
			const auto raw = rawStep(term, "y\n", continuePrompt);
			CHECK(has(raw, "\033[1;38;2;235;120;20mccd2iso\033[1;38;2;205;213;237m:"));
			auto frame = plain(raw);
			CHECK(has(frame, "✓ ccd2iso: ") && has(frame, "alpha_img.iso: IMG → ISO"));
			CHECK(!has(frame, "beta_img.iso") && !has(frame, ": Failed"));
			frame = step(term, "\n", selectionPrompt);
			CHECK(has(frame, "beta.img") && !has(frame, "alpha.img") && !has(frame, "→ ISO"));
			CHECK(readFile(source/"alpha_img.iso") == alpha);
			CHECK(!fs::exists(source/"beta_img.iso") && !fs::exists(source/"broken_img.iso"));
			expectStep(term, "1\n", inputPrompt, "COMPLETED");
			frame = step(term, "n\n", selectionPrompt);
			CHECK(!has(frame, "→ ISO"));
			CHECK(readFile(source/"beta_img.iso") == beta);
			step(term, "\x1b", selectionPrompt);
		}

		/**
		 * @brief Verify the failure report and output cleanup for an invalid image.
		 */
		void checkFailedConversion(TerminalSession& term, const fs::path& source, const fs::path& db) {
			expectStep(term, "3\n", inputPrompt, "FAILED");
			const auto frame = step(term, "Y\n", continuePrompt);
			CHECK(has(frame, "✗ ccd2iso: ") && has(frame, "broken.img: Failed") && !has(frame, "→ ISO"));
			step(term, "\x1b", selectionPrompt);
			CHECK(!fs::exists(source/"broken_img.iso"));
			CHECK(fileLines(db) == (std::vector<std::string>{(source/"alpha_img.iso").string(), (source/"beta_img.iso").string()}));
		}

		/**
		 * @brief Verify how a pre-existing output is reported and retained.
		 */
		void checkSkippedConversion(TerminalSession& term, const fs::path& source, const fs::path& db) {
			// Existing output is a skip and must never be overwritten.
			writeFile(source/"alpha_img.iso", "keep existing ISO");
			writeFile(db, (source/"beta_img.iso").string()+"\n");
			const auto progress = step(term, "1\n", inputPrompt);
			CHECK(has(progress, "SKIPPED") && has(progress, "100% (0/1)") && !has(progress, "Skipped:"));
			const auto frame = step(term, "y\n", continuePrompt);
			CHECK(has(frame, "– ccd2iso: ") && has(frame, "alpha.img: ISOalrExists"));
			CHECK(!has(frame, ": Failed") && !has(frame, "→ ISO"));
			step(term, "\x04", selectionPrompt);
			CHECK(readFile(source/"alpha_img.iso") == "keep existing ISO");
			const auto entries = fileLines(db);
			CHECK(entries.size() == 2 && std::ranges::find(entries, (source/"alpha_img.iso").string()) != entries.end());
		}

		/**
		 * @brief Exercise commands shared by the ISO and image search prompts.
		 */
		void checkImageSearchSharedCommands(TerminalSession& term, const fs::path& db) {
			const auto filters = db.parent_path()/"iso_commander_filter_database.txt";
			const auto paths = db.parent_path()/"iso_commander_path_database.txt";
			const auto originalDb = readFile(db);
			const auto originalPaths = readFile(paths);
			writeFile(filters, "fixture-filter\n");
			const auto frame = step(term, "*stats\n", returnPrompt);
			CHECK(has(frame, "=== ISO Database ===") &&
				has(frame, "=== Cached Entries ===") &&
				has(frame, "BIN/IMG : 3"));
			step(term, "\n", inputPrompt);
			expectStep(term, "!clr_filter\n", continuePrompt, "FilterTerm database cleared successfully.");
			CHECK(readFile(filters).empty());
			step(term, "\n", inputPrompt);
			CHECK(readFile(db) == originalDb && readFile(paths) == originalPaths);
		}

		/**
		 * @brief Check which image paths remain cached after conversion.
		 */
		void checkConversionCache(TerminalSession& term, const fs::path& db) {
			step(term, "\x1b", inputPrompt);
			checkImageSearchSharedCommands(term, db);
			const auto frame = step(term, "ls\n", selectionPrompt);
			CHECK(has(frame, "alpha.img") && has(frame, "beta.img"));
			step(term, "\x1b", inputPrompt);
			expectStep(term, "!clr\n", continuePrompt, "BIN/IMG cache cleared.");
			step(term, "\n", inputPrompt);
			expectStep(term, "ls\n", continuePrompt, "entries to display.");
			step(term, "\n", inputPrompt);
			step(term, "\x1b", mainPrompt); // Convert2ISO submenu
			step(term, "\x1b", mainPrompt); // main menu
		}
		/** @brief Skip one logical conversion but report every explicitly selected physical row. */
		void checkSplitSkip(TerminalSession& term, std::string_view selection) {
			const auto progress = step(term, std::string(selection), inputPrompt);
			CHECK(has(progress, "SKIPPED") && has(progress, "100% (0/1)"));
			const auto frame = step(term, "y\n", continuePrompt);
			CHECK(has(frame, "middle-silence.bin: ISOalrExists"));
			CHECK(!has(frame, "multifile.cue: ISOalrExists") && !has(frame, "multifile_cue.iso: ISOalrExists"));
			const bool all = selection == "1-3\n";
			CHECK(has(frame, "first-data.bin: ISOalrExists") == all);
			CHECK(has(frame, "last-data.bin: ISOalrExists") == all);
			step(term, "\n", selectionPrompt);
		}

		/** @brief Remove a filtered split member, then exhaust the remaining cache. */
		void checkDeletedImages(TerminalSession& term, const fs::path& source) {
			step(term, "/", filterPrompt);
			expectStep(term, "first-data\n", selectionPrompt, "first-data.bin");
			CHECK(fs::remove(source/"first-data.bin"));
			expectStep(term, "1\n", inputPrompt, "FAILED");
			const auto frame = step(term, "n\n", selectionPrompt);
			CHECK(!has(frame, "first-data.bin") && has(frame, "last-data.bin") && has(frame, "middle-silence.bin"));

			CHECK(fs::remove(source/"multifile.cue"));
			CHECK(fs::remove(source/"last-data.bin"));
			CHECK(fs::remove(source/"middle-silence.bin"));
			expectStep(term, "1-2\n", inputPrompt, "FAILED");
			const auto report = step(term, "y\n", continuePrompt);
			CHECK(has(report, "last-data.bin: MissingFile") && has(report, "middle-silence.bin: MissingFile"));
			step(term, "\n", inputPrompt);
			expectStep(term, "ls\n", continuePrompt, "entries to display.");
			step(term, "\n", inputPrompt);
		}

		/** @brief Select physical rows individually or together without duplicating a split job. */
		void checkSplitConversion(TerminalSession& term, const fs::path& source) {
			fs::create_directories(source);
			const auto first = smallIsoVolume(), last = smallIsoVolume(25);
			writeFile(source/"first-data.bin", first);
			writeFile(source/"middle-silence.bin", std::string(2352, '\0'));
			writeFile(source/"last-data.bin", last);
			writeFile(source/"multifile.cue",
				"FILE first-data.bin BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n"
				"FILE middle-silence.bin BINARY\nTRACK 02 AUDIO\nINDEX 01 00:00:00\n"
				"FILE last-data.bin BINARY\nTRACK 03 MODE1/2048\nINDEX 01 00:00:00\n");
			expectStep(term, "2\n", mainPrompt, "Convert2ISO");
			step(term, "1\n", inputPrompt);
			expectStep(term, source.string()+"\n", continuePrompt, "3 {.bin/.img} files found");
			const auto frame = step(term, "\n", selectionPrompt);
			CHECK(has(frame, "first-data.bin") && has(frame, "last-data.bin") && has(frame, "middle-silence.bin"));
			CHECK(!has(frame, "multifile.cue"));
			const auto output = source/"multifile_cue.iso";
			auto expected = first + std::string(2048, '\0') + last;
			expected.replace(16 * 2048, 2 * 2048, last.substr(16 * 2048, 2 * 2048));
			for (const auto& selection : {"3\n", "1-3\n"}) {
				const auto progress = step(term, selection, inputPrompt);
				CHECK(has(progress, "COMPLETED") && has(progress, "100% (1/1)"));
				step(term, "n\n", selectionPrompt);
				CHECK(readFile(output) == expected);
				CHECK(!fs::exists(source/"first-data_bin.iso") && !fs::exists(source/"last-data_bin.iso"));
				CHECK(!fs::exists(source/"middle-silence_bin.iso"));
				checkSplitSkip(term, selection);
				CHECK(readFile(output) == expected);
				CHECK(fs::remove(output));
			}
			checkDeletedImages(term, source);
			step(term, "\x1b", mainPrompt);
			step(term, "\x1b", mainPrompt);
		}

	} // namespace

	/**
	 * @brief Drive the pseudo-terminal scenario for image discovery and conversion.
	 */
	int conversionWorkflowTest(const char* binary) {
		try {
			const auto home = workflowHome();
			const auto db = home/".local/share/isocmd/database/iso_commander_database.txt";
			TempDir fixture;
			const auto source = fixture.path/"images";
			const auto importSource = fixture.path/"import-source";
			const auto paths = db.parent_path()/"iso_commander_path_database.txt";
			const std::string importHistory = importSource.string()+"\n";
			const std::string expectedHistory = importHistory + source.string()+"\n";
			fs::create_directories(source);
			fs::create_directories(importSource);
			fs::create_directories(db.parent_path());
			writeFile(paths, importHistory);
			const std::string alpha(2048, 'A'), beta(2048, 'B');
			auto rawSector = [](const std::string& payload, char mode) {
				std::string data(2352, '\0'); data[15] = mode;
				data.replace(16, payload.size(), payload); return data;
			};
			writeFile(source/"alpha.img", rawSector(alpha, 1));
			writeFile(source/"beta.img", rawSector(beta, 1));
			writeFile(source/"broken.img", rawSector(alpha, 3));
			runMenuWorkflow(binary, [&](TerminalSession& term) {
				discoverConversionImages(term, source);
				CHECK(readFile(paths) == expectedHistory);
				stageFilteredConversion(term);
				checkSuccessfulConversions(term, source, alpha, beta);
				checkFailedConversion(term, source, db);
				checkSkippedConversion(term, source, db);
				checkConversionCache(term, db);
				CHECK(readFile(paths) == expectedHistory);
				checkSplitConversion(term, fixture.path/"split");
			});
			CHECK(readFile(paths) == expectedHistory + (fixture.path/"split").string()+"\n");
			CHECK(readFile(source/"alpha.img") == rawSector(alpha, 1));
			CHECK(readFile(source/"beta.img") == rawSector(beta, 1));
			CHECK(readFile(source/"broken.img") == rawSector(alpha, 3));
			std::cout << "PASS: interactive image discovery and conversion\n";
			return 0;
		} catch (const std::exception& e) {
			std::cerr << isocmd_tests::failureReport("interactive conversion", terminal_diagnostics::preview(e.what())); return 1;
		}
	}
} // namespace isocmd_tests
