// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"
#include "terminalSession.h"

namespace isocmd_tests {
	using namespace terminal_detail;

	namespace {
		constexpr auto selectPrompt = inputPrompt;

		/**
		 * @brief Send one workflow action and wait for its expected screen.
		 */
		std::string workflowStep(TerminalSession& term, std::string_view input, Prompt prompt) {
			const auto start = term.output.size(); term.send(input);
			const auto end = waitForStepPrompt(term, prompt, start);
			return listFrame(term, start, end);
		}

		/**
		 * @brief Check the visible entries and page indicators against the expected slice.
		 */
		void checkWorkflowPage(TerminalSession& term, std::string_view input, std::string_view title,
			std::string_view first, std::string_view absent) {
			const auto frame = workflowStep(term, input, selectPrompt);
			CHECK(has(frame, title) && has(frame, first) && !has(frame, absent));
		}

		/**
		 * @brief Drive a live filter preview and inspect the resulting list.
		 */
		std::string workflowPreview(TerminalSession& term, std::string_view key, std::string_view query) {
			const auto start = term.output.size(); term.send(key);
			return queryFrame(term, start, query);
		}

		/**
		 * @brief Navigate between list pages and check the displayed entries.
		 */
		void checkWorkflowPagination(TerminalSession& term, const fs::path& db) {
			CHECK(has(listFrame(term, 0, waitForNewInput(term)), "Main Menu"));
			workflowStep(term, "1\n", inputPrompt);
			checkWorkflowPage(term, "5\n", "Page 1/4", "groupalpha1.iso", "groupalpha3.iso");
			// The no-redraw path rewinds the prompt row. Keep that erase and repaint atomic.
			const auto original = readFile(db);
			const auto missing = (db.parent_path()/"missing-idle.iso").string();
			writeFile(db, original + missing + "\n");
			const auto burstStart = term.output.size();
			term.send("\n\n\n\n");
			auto row = burstStart;
			for (int i = 0; i < 4; ++i) {
				row = waitForAtomicPrompt(term, row);
			}
			CHECK(has(readFile(db), missing));
			checkWorkflowPage(term, "\x1b[5~", "Page 1/4", "groupalpha1.iso", "groupalpha3.iso");
			checkWorkflowPage(term, "\x1b[6~", "Page 2/4", "groupalpha3.iso", "groupalpha1.iso");
			checkWorkflowPage(term, "g4\n", "Page 4/4", "groupbeta1.iso", "groupalpha1.iso");
			checkWorkflowPage(term, "\x1b[6~", "Page 4/4", "groupbeta1.iso", "groupalpha1.iso");
			checkWorkflowPage(term, "g1\n", "Page 1/4", "groupalpha1.iso", "groupbeta1.iso");
		}

		/** @brief A short manual scan must lock filtering until the sync banner disappears. */
		void checkRefreshBanner(TerminalSession& term) {
			const auto start = term.output.size();
			term.send("R");
			const auto shown = waitForNewInput(term, start);
			CHECK(has(listFrame(term, start, shown), "Syncing: NewISO"));
			term.send("/");
			const auto locked = term.waitFor("Filtering locked during sync", shown);
			const auto lockedEnd = waitForInputRow(term, locked);
			CHECK(has(listFrame(term, shown, lockedEnd), "Syncing: NewISO"));
			const auto next = term.waitFor("groupalpha1.iso", lockedEnd);
			const auto frame = listFrame(term, lockedEnd, waitForInputRow(term, next));
			CHECK(has(frame, "groupalpha1.iso") && !has(frame, "Syncing: NewISO"));
		}

		/** @brief Reopening Copy during sync must apply entry-time cleanup immediately. */
		void checkRefreshReentry(TerminalSession& term, const fs::path& source, const fs::path& db) {
			const auto first = source/"groupalpha1.iso", hidden = source/"reentry.tmp";
			fs::rename(first, hidden);
			const auto syncing = workflowStep(term, "R", selectPrompt);
			CHECK(has(syncing, "Syncing: NewISO") && has(syncing, "groupalpha1.iso"));
			workflowStep(term, "\x1b", inputPrompt);
			const auto start = term.output.size();
			term.send("5\n");
			const auto end = waitForNewInput(term, start);
			const auto reopened = listFrame(term, start, end);
			CHECK(has(reopened, "groupalpha3.iso") && !has(reopened, "groupalpha1.iso"));
			CHECK(!has(readFile(db), first.string()));
			if (has(reopened, "Syncing: NewISO")) {
				waitForInputRow(term, term.waitFor("groupalpha3.iso", end));
			}

			fs::rename(hidden, first);
			const auto restore = term.output.size();
			term.send("R");
			waitForInputRow(term, term.waitFor("groupalpha1.iso", restore));
		}

		/** @brief Help must retain a completed refresh until the first list redraw. */
		void checkRefreshDuringHelp(TerminalSession& term, const fs::path& source, const fs::path& db) {
			const auto first = source/"groupalpha1.iso", hidden = source/"help.tmp";
			fs::rename(first, hidden);
			CHECK(has(workflowStep(term, "?", pausePrompt), "Selecting Files"));
			CHECK(has(workflowStep(term, "\n", selectPrompt), "groupalpha1.iso"));
			CHECK(has(readFile(db), first.string()));

			CHECK(has(workflowStep(term, "R", selectPrompt), "Syncing: NewISO"));
			CHECK(has(workflowStep(term, "?", pausePrompt), "Selecting Files"));
			// Keep the blocking Help screen open past the watcher's 500 ms banner interval.
			std::this_thread::sleep_for(std::chrono::seconds(1));
			checkWorkflowPage(term, "\n", "Page 1/4", "groupalpha3.iso", "groupalpha1.iso");
			CHECK(!has(readFile(db), first.string()));

			fs::rename(hidden, first);
			const auto syncing = workflowStep(term, "R", selectPrompt);
			CHECK(has(syncing, "Syncing: NewISO") && !has(syncing, "groupalpha1.iso"));
			const auto restored = term.waitFor("groupalpha1.iso", term.output.size());
			waitForInputRow(term, restored);
		}

		/** @brief Removing row one during refresh must not redirect an unfinished row-two copy. */
		void checkRefreshSelection(TerminalSession& term, const fs::path& source) {
			const auto first = source/"groupalpha1.iso", hidden = source/"offline.tmp";
			fs::rename(first, hidden);
			const auto start = term.output.size();
			term.send("R");
			const auto shown = waitForNewInput(term, start);
			CHECK(has(listFrame(term, start, shown), "Syncing: NewISO"));
			term.send("2");
			const auto typed = waitForInputRow(term, shown);
			CHECK(inputRow(term, typed).ends_with("2"));
			const auto refreshed = term.waitFor("groupalpha2.iso", typed);
			const auto end = waitForInputRow(term, refreshed);
			const auto frame = listFrame(term, typed, end);
			CHECK(has(frame, "groupalpha2.iso") && has(frame, "groupalpha3.iso"));
			CHECK(!has(frame, "groupalpha1.iso") && inputRow(term, end) == inputRow(term, shown));
			CHECK(has(workflowStep(term, "\n", selectPrompt), "IDX"));

			fs::rename(hidden, first);
			const auto syncing = workflowStep(term, "R", selectPrompt);
			CHECK(has(syncing, "Syncing: NewISO") && !has(syncing, "groupalpha1.iso"));
			const auto restored = term.waitFor("groupalpha1.iso", term.output.size());
			waitForInputRow(term, restored);
		}

		/**
		 * @brief Verify cursor placement when the filter exceeds the visible row.
		 */
		void checkLongFilterInput(TerminalSession& term) {
			// A long no-match query must scroll only the input, not the Filter label.
			const std::string query = "FILTER-START!" + std::string(2400, 'z') + "FILTER-TAIL!";
			auto begin = term.output.size();
			term.send("\x15\033[200~" + query + "\033[201~");
			auto frame = queryFrame(term, begin, "FILTER-TAIL!", true);
			std::size_t end;
			CHECK(has(frame, "No filter results"));
			CHECK(has(frame, term.filterLabel) && has(frame, "FILTER-TAIL!"));
			begin = term.output.size(); term.send("\033[H");
			end = term.waitFor("FILTER-START!", begin);
			end = waitForInputRow(term, end);
			const auto row = inputRow(term, end);
			CHECK(row.starts_with(term.filterLabel + "FILTER-START!"));
			CHECK(!has(row, "FILTER-TAIL!") && !row.ends_with("z"));
			begin = term.output.size(); term.send("\033[F");
			end = term.waitFor("FILTER-TAIL!", begin);
			term.waitFor("\033[K\r", end);
			begin = term.output.size(); term.resize(18, 55);
			CHECK(has(queryFrame(term, begin, "FILTER-TAIL!", true), term.filterLabel));
			begin = term.output.size(); term.resize(18, 95);
			CHECK(has(queryFrame(term, begin, "FILTER-TAIL!", true), term.filterLabel));
			frame = workflowPreview(term, "\x15zzzz-no-fixture", "zzzz-no-fixture");
			CHECK(has(frame, "No filter results"));
		}

		/**
		 * @brief Inspect the live match list before committing the query.
		 */
		void checkWorkflowFilterPreview(TerminalSession& term) {
			// Stage a selection before preview; cancellation must retain it.
			CHECK(has(workflowStep(term, "1;\n", selectPrompt), "Pending Indices"));
			workflowStep(term, "/", filterPrompt);
			auto begin = term.output.size(); term.send("groupalpha");
			auto frame = queryFrame(term, begin, "groupalpha");
			CHECK(has(frame, "groupalpha1.iso") && !has(frame, "groupbeta1.iso"));
			frame = workflowPreview(term, "\x1b[6~", "groupalpha");
			CHECK(has(frame, "groupalpha3.iso") && !has(frame, "groupalpha1.iso"));
			frame = workflowPreview(term, "\x1b[6~", "groupalpha"); CHECK(has(frame, "groupalpha5.iso"));
			frame = workflowPreview(term, "\x1b[6~", "groupalpha"); CHECK(has(frame, "groupalpha5.iso"));
			frame = workflowPreview(term, "\x1b[5~", "groupalpha"); CHECK(has(frame, "groupalpha3.iso"));
			begin = term.output.size(); term.resize(18, 95);
			frame = queryFrame(term, begin, "groupalpha");
			CHECK(has(frame, "groupalpha3.iso") && !has(frame, "groupalpha1.iso"));
			frame = workflowPreview(term, "\x1b[5~", "groupalpha");
			CHECK(has(frame, "groupalpha1.iso") && !has(frame, "groupalpha3.iso"));
			frame = workflowPreview(term, "\x1b[6~", "groupalpha");
			CHECK(has(frame, "groupalpha3.iso"));
			// Changing query resets scroll; widening must use original source.
			frame = workflowPreview(term, "\x15groupbeta", "groupbeta");
			CHECK(has(frame, "groupbeta1.iso") && !has(frame, "groupalpha1.iso"));
			frame = workflowPreview(term, "\x15zzzz-no-fixture", "zzzz-no-fixture");
			CHECK(has(frame, "No filter results"));
			checkLongFilterInput(term);
			// No-match Enter must leave us in the filter prompt.
			const auto label = term.filterLabel;
			workflowStep(term, "\n", filterPrompt);
			CHECK(term.filterLabel == label);
			CHECK(has(workflowStep(term, "\x1b", selectPrompt), "Pending Indices"));
		}

		/**
		 * @brief Verify that committing a filter updates the list and keeps staged paths.
		 */
		void checkWorkflowCommittedFilters(TerminalSession& term) {
			// Commit a non-overlapping filter, then replace it from the source.
			workflowStep(term, "/", filterPrompt); auto frame = workflowPreview(term, "groupbeta", "groupbeta");
			CHECK(has(frame, "groupbeta1.iso"));
			frame = workflowStep(term, "\n", selectPrompt); CHECK(has(frame, "groupbeta1.iso") && !has(frame, "groupalpha1.iso"));
			// Delete the previously committed filter through history navigation.
			workflowStep(term, "/", filterPrompt); frame = workflowPreview(term, "\x1b[A\x15\x1b[Bgroupalpha", "groupalpha");
			CHECK(has(frame, "groupalpha1.iso"));
			frame = workflowStep(term, "\n", selectPrompt); CHECK(has(frame, "groupalpha1.iso") && !has(frame, "groupbeta1.iso"));
			CHECK(has(frame, "Pending Indices"));
			checkWorkflowPage(term, "\x1b[6~", "Page 2/3", "groupalpha3.iso", "groupalpha1.iso");
			workflowStep(term, "\x1b", selectPrompt); // clear committed filter
		}

		/**
		 * @brief Check directory clipping and restoration without leaving the prompt.
		 */
		void checkFilePreviewResize(TerminalSession& term, const std::string& filename) {
			const auto start = term.output.size();
			term.resize(24, 32);
			const auto end = waitForRepaintedInput(term, start);
			const auto narrow = listFrame(term, start, end);
			CHECK(has(narrow, "-> …") && has(narrow, "/" + filename + "\n"));

			const auto restore = term.output.size();
			term.resize(24, 120);
			const auto next = waitForRepaintedInput(term, restore);
			const auto wide = listFrame(term, restore, next);
			CHECK(has(wide, "-> /") && has(wide, "/" + filename + "\n"));
		}

		/** @brief Read actual ownership, independently of the production resolver. */
		posix::Stat ownershipStat(const fs::path& path) {
			posix::Stat st{};
			CHECK(posix::stat(path.c_str(), &st) == 0);
			return st;
		}

		void checkOwner(const fs::path& path, posix::uid_t uid, posix::gid_t gid) {
			const auto st = ownershipStat(path);
			CHECK(st.st_uid == uid && st.st_gid == gid);
		}

		bool privilegedOwnershipWorkflow() {
			return std::getenv("ISOCMD_TEST_OWNERSHIP") != nullptr;
		}

		void checkTransferOwner(const fs::path& path, bool directory = false) {
			const bool privileged = privilegedOwnershipWorkflow();
			const auto uid = privileged ? posix::uid_t{12345} : posix::geteuid();
			const auto gid = privileged ? posix::gid_t{23456} : posix::getegid();
			// Newly created directories retain an inherited setgid group.
			const auto parent = ownershipStat(path.parent_path());
			const bool setgidFixture = privileged &&
				std::string_view(std::getenv("ISOCMD_TEST_OWNERSHIP")) == "setgid";
			const auto expectedGroup = directory && setgidFixture ? posix::gid_t{23457}
				: directory && (parent.st_mode & 02000) ? parent.st_gid : gid;
			checkOwner(path, uid, expectedGroup);
			if (directory && setgidFixture) {
				CHECK(ownershipStat(path).st_mode & 02000);
			}
		}

		/**
		 * @brief Drive a copy from the interactive selection screen and check its destination.
		 */
		void checkWorkflowCopy(TerminalSession& term, const fs::path& source, const fs::path& dest) {
			// Execute the original staged path, regardless of filter history.
			workflowStep(term, "P", inputPrompt);
			checkFilePreviewResize(term, "groupalpha1.iso");
			const auto other = dest.parent_path().parent_path()/"second destination";
			const auto existingParent = dest.parent_path().parent_path();
			const auto parentMode = fs::status(existingParent).permissions();
			const auto parentOwner = ownershipStat(existingParent);
			const auto sourceOwner = ownershipStat(source/"groupalpha1.iso");
			const auto modeReference = existingParent/"mode-reference";
			fs::create_directory(modeReference);
			CHECK(!fs::exists(dest) && !fs::exists(other));
			// Reject an invalid later token before creating any directories.
			const auto rejected = workflowStep(term, dest.string()+";"+(source/"groupalpha1.iso").string()+"\n", inputPrompt);
			CHECK(has(rejected, "is not a directory") && !fs::exists(dest));
			// Clearing a recalled import path must not delete it from disk.
			auto begin = term.output.size(); term.send("\x1b[A\x15\x1b[B"+dest.string()+"/;"+other.string()+"\n");
			auto end = waitForNewInput(term, begin);
			CHECK(has(plain(std::string_view(term.output).substr(begin, end-begin)), "COMPLETED"));
			begin = term.output.size(); term.resize(20, 110);
			end = waitForRepaintedInput(term, begin);
			CHECK(has(plain(std::string_view(term.output).substr(begin, end-begin)), "COMPLETED"));
			auto frame = workflowStep(term, "y\n", pausePrompt);
			CHECK(has(frame, "✓ cp: ") && has(frame, " → "+(dest/"groupalpha1.iso").string()));
			CHECK(has(frame, " → "+(other/"groupalpha1.iso").string()));
			CHECK(!has(frame, "groupalpha2.iso"));
			begin = term.output.size(); term.resize(24, 120);
			end = term.waitFor(terminal_sync::pause, begin);
			frame = listFrame(term, begin, end);
			CHECK(has(frame, "✓ cp: ") && has(frame, " → "+(dest/"groupalpha1.iso").string()));
			CHECK(has(frame, " → "+(other/"groupalpha1.iso").string()));
			CHECK(readFile(dest/"groupalpha1.iso") == readFile(source/"groupalpha1.iso"));
			CHECK(readFile(other/"groupalpha1.iso") == readFile(source/"groupalpha1.iso"));
			CHECK(fs::status(existingParent).permissions() == parentMode);
			checkOwner(existingParent, parentOwner.st_uid, parentOwner.st_gid);
			checkOwner(source/"groupalpha1.iso", sourceOwner.st_uid, sourceOwner.st_gid);
			for (const auto& dir : {dest.parent_path(), dest, other}) {
				checkTransferOwner(dir, true);
			}
			checkTransferOwner(dest/"groupalpha1.iso");
			checkTransferOwner(other/"groupalpha1.iso");
			CHECK(fs::status(dest).permissions() == fs::status(modeReference).permissions());
			CHECK(fs::status(other).permissions() == fs::status(modeReference).permissions());
			frame = workflowStep(term, "\n", selectPrompt);
			CHECK(!has(frame, "✓ cp: "));
		}

		/**
		 * @brief Confirm deletion through the menu and inspect the remaining files.
		 */
		void checkWorkflowDelete(TerminalSession& term, const fs::path& source) {
			// Return to menu; exercise delete rejection followed by confirmation.
			workflowStep(term, "\x1b", inputPrompt);
			workflowStep(term, "3\n", selectPrompt);
			workflowStep(term, "1\n", inputPrompt);
			checkFilePreviewResize(term, "groupalpha1.iso");
			workflowStep(term, "n\n", selectPrompt); CHECK(fs::exists(source/"groupalpha1.iso"));
			workflowStep(term, "1\n", inputPrompt);
			const auto begin = term.output.size(); term.send("y\n"); waitForNewInput(term, begin);
			auto frame = workflowStep(term, "Y\n", pausePrompt);
			CHECK(has(frame, "✓ rm: ") && has(frame, "groupalpha1.iso: Deleted") && !has(frame, "✓ cp: "));
			frame = workflowStep(term, "\x1b", selectPrompt);
			CHECK(!has(frame, "✓ rm: ") && !fs::exists(source/"groupalpha1.iso"));
			CHECK(fs::exists(source/"groupalpha2.iso"));
		}

		/**
		 * @brief Transfer a staged path through the move prompt and check the filesystem.
		 */
		void checkWorkflowMove(TerminalSession& term, const fs::path& source, const fs::path& dest) {
			// The source directory sorts before the destination; the deleted
			// first row is now replaced by alpha2. Move it to a new nested dir.
			workflowStep(term, "\x1b", inputPrompt);
			auto frame = workflowStep(term, "4\n", selectPrompt); CHECK(has(frame, "groupalpha2.iso"));
			workflowStep(term, "1\n", inputPrompt);
			checkFilePreviewResize(term, "groupalpha2.iso");
			const auto original = ownershipStat(source/"groupalpha2.iso");
			CHECK(!fs::exists(dest));
			const auto begin = term.output.size(); term.send(dest.string()+"\n");
			waitForNewInput(term, begin);
			frame = workflowStep(term, "y\n", pausePrompt);
			CHECK(has(frame, "✓ mv: ") && has(frame, " → "+(dest/"groupalpha2.iso").string()) && !has(frame, "✓ rm: ") && !has(frame, "✓ cp: "));
			frame = workflowStep(term, "\x04", selectPrompt);
			CHECK(!has(frame, "✓ mv: ") && !fs::exists(source/"groupalpha2.iso"));
			CHECK(readFile(dest/"groupalpha2.iso") == "fixture payload: groupalpha2.iso");
			CHECK(fs::exists(source/"groupalpha3.iso"));
			checkTransferOwner(dest.parent_path(), true);
			checkTransferOwner(dest, true);
			// A same-filesystem rename preserves the original inode and its ownership.
			const auto moved = ownershipStat(dest/"groupalpha2.iso");
			CHECK(moved.st_dev == original.st_dev && moved.st_ino == original.st_ino);
			CHECK(moved.st_uid == original.st_uid && moved.st_gid == original.st_gid);
		}

		/**
		 * @brief Exercise an existing destination through the transfer prompt.
		 */
		void checkWorkflowDestinationConflict(TerminalSession& term, const fs::path& src,
			const fs::path& dest, const fs::path& db) {
			// With no successful transfers, the existing destination must still be imported.
			fs::create_directories(dest);
			const auto dst = dest/src.filename();
			const auto original = readFile(src);
			writeFile(dst, "existing destination");
			const auto originalOwner = ownershipStat(dst);
			const auto originalDirectoryOwner = ownershipStat(dest);
			const std::string entry = "\n" + dst.string() + "\n";
			CHECK(!has("\n" + readFile(db), entry));
			workflowStep(term, "1\n", inputPrompt);
			const auto begin = term.output.size(); term.send(dest.string()+"\n");
			const auto end = waitForNewInput(term, begin);
			CHECK(has(plain(std::string_view(term.output).substr(begin, end-begin)), "FAILED"));
			const auto frame = workflowStep(term, "y\n", pausePrompt);
			CHECK(has(frame, "ISOalrExists (use -o)") && has(frame, dst.string()));
			CHECK(readFile(src) == original && readFile(dst) == "existing destination");
			checkOwner(dst, originalOwner.st_uid, originalOwner.st_gid);
			checkOwner(dest, originalDirectoryOwner.st_uid, originalDirectoryOwner.st_gid);
			CHECK(has("\n" + readFile(db), entry));
			workflowStep(term, "\n", selectPrompt);
		}

		/** @brief Keep the previous filter snapshot when one refresh adds and prunes rows. */
		void checkFilteredRefresh(TerminalSession& term, const fs::path& source, const fs::path& db) {
			workflowStep(term, "/", filterPrompt);
			workflowPreview(term, "groupbeta", "groupbeta");
			const auto before = workflowStep(term, "\n", selectPrompt);
			CHECK(has(before, "groupbeta1.iso") && has(before, "groupbeta2.iso"));
			CHECK(fs::remove(source/"groupbeta2.iso"));
			writeFile(source/"groupbeta3.iso", "new match");

			const auto banner = workflowStep(term, "R", selectPrompt);
			CHECK(has(banner, "Syncing: NewISO"));
			const auto start = term.output.size();
			const auto match = term.waitFor("groupbeta3.iso", start);
			const auto frame = listFrame(term, start, waitForInputRow(term, match));
			CHECK(has(frame, "groupbeta1.iso") && !has(frame, "groupbeta2.iso"));
			CHECK(has(readFile(db), "groupbeta3.iso") && !has(readFile(db), "groupbeta2.iso"));
		}

		/** @brief Empty the filtered list during input and return directly to ManageISO. */
		void checkEmptyRefresh(TerminalSession& term, const fs::path& source, const fs::path& dest,
			const fs::path& db) {
			fs::rename(source, source.parent_path()/"offline-source");
			fs::rename(dest, dest.parent_path()/"offline-destination");
			CHECK(has(workflowStep(term, "R", selectPrompt), "Syncing: NewISO"));
			const auto start = term.output.size();
			term.send("1");
			const auto pause = waitForStepPrompt(term, pausePrompt, start);
			CHECK(has(listFrame(term, start, pause), "ISO database is empty"));
			CHECK(readFile(db).empty());
			CHECK(has(workflowStep(term, "\n", inputPrompt), "1. Mount"));
		}

		/**
		 * @brief Leave the interactive workflow and verify child termination.
		 */
		void finishWorkflow(TerminalSession& term) {
			workflowStep(term, "\x1b", inputPrompt);
			// Observe the exit action's clear-screen sequence before waiting
			// for shutdown, distinguishing lost input from a cleanup hang.
			const auto begin = term.output.size(); term.send("5\n");
			term.waitFor("\033[2J\033[3J\033[H", begin);
			term.waitForExit();
		}
	} // namespace

	/**
	 * @brief Drive the pseudo-terminal scenario for interactive selection and file operations.
	 */
	int workflowTest(const char* binary) {
		try {
			const char* sandbox = std::getenv("ISOCMD_TEST_SANDBOX");
			const char* home = std::getenv("HOME");
			CHECK(sandbox && home && fs::path(home) == fs::path(sandbox)/"home");
			TempDir fixture;
			const auto source = fixture.path/"aa-source", dest = fixture.path/"zz-destination";
			fs::create_directories(source); fs::create_directories(dest);
			if (privilegedOwnershipWorkflow()) {
				CHECK(posix::geteuid() == 0);
				if (std::string_view(std::getenv("ISOCMD_TEST_OWNERSHIP")) == "setgid") {
					CHECK(posix::chown(dest.c_str(), 0, 23457) == 0);
					fs::permissions(dest, fs::perms::set_gid, fs::perm_options::add);
				}
			}
			std::string database;
			for (const std::string name : {"groupalpha1.iso", "groupalpha2.iso", "groupalpha3.iso", "groupalpha4.iso",
			         "groupalpha5.iso", "groupalpha6.iso", "groupbeta1.iso", "groupbeta2.iso"}) {
				writeFile(source/name, "fixture payload: "+name);
				database += (source/name).string()+"\n";
			}
			const auto db = fs::path(home)/".local/share/isocmd/database/iso_commander_database.txt";
			const auto paths = db.parent_path()/"iso_commander_path_database.txt";
			const std::string importHistory = source.string()+"\n";
			const auto config = fs::path(home)/".config/isocmd/config";
			fs::create_directories(db.parent_path()); fs::create_directories(config.parent_path());
			writeFile(db, database); writeFile(paths, importHistory); writeFile(config, "pagination = 2\nauto_update = off\nfilenames_only = off\n");
			TerminalSession term(binary, nullptr, 120);
			try {
				checkWorkflowPagination(term, db);
				checkRefreshBanner(term);
				CHECK(readFile(db) == database);
				checkRefreshReentry(term, source, db);
				checkRefreshDuringHelp(term, source, db);
				checkRefreshSelection(term, source);
				checkWorkflowFilterPreview(term);
				checkWorkflowCommittedFilters(term);
				const auto filters = db.parent_path()/"iso_commander_filter_database.txt";
				CHECK(has(readFile(filters), "groupalpha\n") && !has(readFile(filters), "groupbeta\n"));
				checkWorkflowCopy(term, source, dest/"copy"/"nested");
				checkWorkflowDestinationConflict(term, source/"groupalpha1.iso", dest/"copy-conflict", db);
				CHECK(readFile(paths) == importHistory);
				checkWorkflowDelete(term, source);
				checkWorkflowMove(term, source, dest/"move"/"nested");
				checkWorkflowDestinationConflict(term, source/"groupalpha3.iso", dest/"move-conflict", db);
				CHECK(readFile(paths) == importHistory);
				checkFilteredRefresh(term, source, db);
				checkEmptyRefresh(term, source, dest, db);
				finishWorkflow(term);
				CHECK(readFile(paths) == importHistory);
			} catch (...) { printOutput(term.output); throw; }
			std::cout<<"PASS: interactive pagination, filtering and file operations\n";
			return 0;
		} catch (const std::exception& e) { std::cerr << isocmd_tests::failureReport("interactive workflows", terminal_diagnostics::preview(e.what())); return 1; }
	}
} // namespace isocmd_tests
