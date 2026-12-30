// SPDX-License-Identifier: GPL-3.0-or-later

/** @file persistence.cpp
 * @brief Exercise publication failures and process death at the rename boundary.
 */

#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#include "../common/ioFaults.h"

import isocmd.backend.config.paths;
import isocmd.backend.config.settings;
import isocmd.backend.database.storage;

namespace {
	enum class Publish { Normal, Fail, Pause };
	thread_local Publish action = Publish::Normal;
	thread_local std::string destination;
} // namespace

extern "C" int __real_rename(const char*, const char*);

/** @brief Intercept only the selected replacement in the integration test thread. */
extern "C" int __wrap_rename(const char* from, const char* to) {
	if (action != Publish::Normal && destination == to) {
		if (std::exchange(action, Publish::Normal) == Publish::Fail) {
			posix::error() = EIO;
			return -1;
		}
		std::raise(SIGSTOP);
	}
	return __real_rename(from, to);
}

namespace isocmd_tests {
	namespace {
		using namespace io_faults;

		/** @brief Failed saves must leave the previous contents and no new temporary files. */
		void failedSaves(const fs::path& path, const auto& save) {
			const auto original = readFile(path);
			const auto count = [&] { return std::distance(fs::directory_iterator(path.parent_path()), {}); };
			const auto initial = count();
			for (auto call : {Call::Write, Call::Fsync}) {
				Plan plan;
				auto& rule = plan[call];
				if (call == Call::Write) {
					rule.setOutputsIn(path.parent_path(), {shortTransfer(3), error(ENOSPC)});
				} else {
					rule.setOutputsIn(path.parent_path(), {error(EIO)});
				}
				{
					Scope scope(plan);
					CHECK(!save());
				}
				CHECK(rule.consumed() && count() == initial);
				CHECK_EQ(readFile(path), original);
			}
			destination = path.string();
			action = Publish::Fail;
			const bool saved = save();
			CHECK(std::exchange(action, Publish::Normal) == Publish::Normal);
			CHECK(!saved && count() == initial);
			CHECK_EQ(readFile(path), original);
		}

		/** @brief Stop after the complete file has been synced, just before publication. */
		void pausedWriter(const fs::path& db, bool terminate) {
			const auto child = posix::fork();
			CHECK(child >= 0);
			if (!child) {
				destination = db.string();
				action = Publish::Pause;
				const auto result = saveToDatabase({"/second.iso"});
				posix::_exit(result.status == DatabaseSaveStatus::Updated ? 0 : 1);
			}
			int status = 0;
			CHECK(posix::waitpid(child, &status, posix::kWUNTRACED) == child && WIFSTOPPED(status));
			const bool oldVisible = readFile(db) == "/first.iso\n";
			CHECK(posix::kill(child, terminate ? SIGKILL : SIGCONT) == 0);
			CHECK(posix::waitpid(child, &status, 0) == child);
			CHECK(oldVisible);
			if (terminate) {
				CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
				CHECK_EQ(readFile(db), "/first.iso\n");
			} else {
				CHECK(posix::exited(status) && posix::exitStatus(status) == 0);
				CHECK_EQ(readFile(db), "/first.iso\n/second.iso\n");
			}
		}

		/** @brief A failed directory sync happens after the new snapshot becomes visible. */
		void directorySyncFailure(const fs::path& db) {
			ReadFd dir(db.parent_path());
			Plan plan;
			plan[Call::Fsync].set(Identity(dir.fd), {error(EIO)});
			{
				Scope scope(plan);
				CHECK(saveToDatabase({"/third.iso"}).status == DatabaseSaveStatus::Failed);
			}
			CHECK(plan[Call::Fsync].consumed());
			CHECK_EQ(readFile(db), "/first.iso\n/second.iso\n/third.iso\n");
			CHECK(saveToDatabase({"/third.iso"}).status == DatabaseSaveStatus::Unchanged);
		}
	} // namespace

	/** @brief Exercise the application save paths in the runner's private HOME. */
	void persistenceFailures() {
		TempDir tmp;
		const auto config = tmp.path / "settings";
		CHECK(writeConfig(config.string(), {{"pagination", "25"}}));
		const auto save = [&] { return writeConfig(config.string(), {{"pagination", "17"}}); };
		failedSaves(config, save);
		CHECK(save() && readFile(config).contains("pagination = 17"));
		const fs::path db = GlobalState::databaseFilePath;
		const auto sandbox = std::getenv("ISOCMD_TEST_SANDBOX");
		CHECK(sandbox && db.parent_path() == fs::path(sandbox) / "home/.local/share/isocmd/database");
		CHECK(!fs::exists(db));
		struct Cleanup {
			fs::path path;
			~Cleanup() {
				std::error_code ec;
				fs::remove(path, ec);
			}
		} cleanup{db};
		CHECK(saveToDatabase({"/first.iso"}).status == DatabaseSaveStatus::Updated);
		failedSaves(db, [] { return saveToDatabase({"/second.iso"}).status != DatabaseSaveStatus::Failed; });
		pausedWriter(db, true);
		std::ifstream reader(db);
		pausedWriter(db, false);
		std::string line;
		CHECK(std::getline(reader, line) && line == "/first.iso" && !std::getline(reader, line));
		directorySyncFailure(db);
	}
} // namespace isocmd_tests
