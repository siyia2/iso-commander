// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file transferFaults.cpp
 * @brief Injects write and close failures into copy and move destinations.
 */

#include <cerrno>
#include "../common/ioFaults.h"

import isocmd.backend.infra.cancellation;
import isocmd.backend.ops.cpMvRm.engine;
import isocmd.backend.ops.shared.results;
import isocmd.backend.ops.shared.diagnostics;

namespace isocmd_tests {
	namespace {
		using io_faults::Call;
		using io_faults::Plan;
		using io_faults::Scope;
		using io_faults::Step;

		/** @brief Make replayed or skipped bytes visible after a short write. */
		std::string transferPayload() {
			std::string bytes(64 * 1024, '\0');
			for (std::size_t i = 0; i < bytes.size(); ++i) {
				bytes[i] = static_cast<char>(i ^ (i >> 8));
			}
			return bytes;
		}

		struct Outcome {
			std::size_t done, failed, bytes, imported;
		};

		Outcome transfer(const fs::path& src, const std::string& destinations, FileOperation operation,
			bool overwrite = false) {
			std::vector<std::string> sources{src.string()};
			std::atomic<std::size_t> bytes{0}, done{0}, failed{0}, cancelled{0};
			std::vector<std::string> paths;
			std::mutex mutex;
			FileOperationOptions options{sources, destinations, operation, overwrite};
			FileOperationProgress progress{bytes, done, failed, paths, mutex, &cancelled};
			clearGlobalVerboseSets();
			GlobalState::g_operationCancelled = false;
			executeFileOperationChunk(options, {1}, progress);
			CHECK(cancelled == 0);
			return {done, failed, bytes, paths.size()};
		}

		/** @brief No temporary file, and nothing else unexpected, may remain. */
		std::size_t entries(const fs::path& directory) {
			return static_cast<std::size_t>(std::distance(fs::directory_iterator(directory), {}));
		}

		struct Fault {
			std::string_view name;
			Call call;
			std::vector<Step> steps;
			bool succeeds;
		};

		std::vector<Fault> faults() {
			using namespace io_faults;
			return {
				{"write ENOSPC", Call::Write, {error(ENOSPC)}, false},
				{"write EIO", Call::Write, {error(EIO)}, false},
				{"write EDQUOT after partial", Call::Write, {shortTransfer(1000), error(EDQUOT)}, false},
				{"write returns zero", Call::Write, {zero()}, false},
				{"close EIO", Call::Close, {error(EIO)}, false},
				{"close EINTR", Call::Close, {error(EINTR)}, false},
				{"write EINTR", Call::Write, {error(EINTR)}, true},
				{"short write", Call::Write, {shortTransfer(1000)}, true},
			};
		}

		void setFault(Plan& plan, const Fault& fault, const fs::path& directory) {
			auto& rule = plan[fault.call];
			if (fault.steps.size() == 2) {
				rule.setOutputsIn(directory, {fault.steps[0], fault.steps[1]});
			} else {
				rule.setOutputsIn(directory, {fault.steps[0]});
			}
		}

		/** @brief A copy either publishes complete bytes or leaves the destination as it was. */
		void copyCase(const Fault& fault, bool overwrite) {
			TempDir tmp;
			const auto src = tmp.path / "source.iso", dir = tmp.path / "dest";
			const auto payload = transferPayload();
			writeFile(src, payload);
			fs::create_directory(dir);
			if (overwrite) {
				writeFile(dir / "source.iso", "old contents");
			}
			Plan plan;
			setFault(plan, fault, dir);
			Outcome result{};
			{
				Scope scope(plan);
				result = transfer(src, dir.string(), FileOperation::Copy, overwrite);
			}
			CHECK(plan[fault.call].consumed());
			CHECK(readFile(src) == payload);
			if (fault.succeeds) {
				CHECK(result.done == 1 && result.failed == 0 && result.imported == 1);
				CHECK(result.bytes == payload.size() && readFile(dir / "source.iso") == payload);
				CHECK(entries(dir) == 1);
			} else {
				CHECK(result.done == 0 && result.failed == 1 && result.imported == 0);
				CHECK(entries(dir) == (overwrite ? 1u : 0u));
				if (overwrite) {
					CHECK(readFile(dir / "source.iso") == "old contents");
				}
				// Nothing latched: the same copy now succeeds.
				const auto retry = transfer(src, dir.string(), FileOperation::Copy, overwrite);
				CHECK(retry.done == 1 && retry.failed == 0 && readFile(dir / "source.iso") == payload);
			}
		}

		/**
		 * @brief In a two-target move, fail the first target's copy. The second target
		 * receives the source by rename, so the data survives there.
		 */
		void multiMoveOneFails(const Fault& fault) {
			TempDir tmp;
			const auto src = tmp.path / "source.iso", bad = tmp.path / "bad", good = tmp.path / "good";
			const auto payload = transferPayload();
			writeFile(src, payload);
			fs::create_directory(bad);
			fs::create_directory(good);
			Plan plan;
			setFault(plan, fault, bad);
			Outcome result{};
			{
				Scope scope(plan);
				result = transfer(src, bad.string() + ';' + good.string(), FileOperation::Move);
			}
			CHECK(plan[fault.call].consumed());
			CHECK(result.done == 1 && result.failed == 1 && result.imported == 1);
			CHECK(!fs::exists(src) && readFile(good / "source.iso") == payload && entries(bad) == 0);
		}

		/** @brief Check move and copy diagnostics without replacing the competing file. */
		void checkLateConflictReporting(OperationContext& ctx, const TransferPaths& paths) {
			const auto directory = paths.destPath.parent_path();
			const auto& records = ctx.records;
			const auto& done = *ctx.completedTasks;
			const auto& failed = *ctx.failedTasks;
			const auto& bytes = *ctx.completedBytes;
			Plan plan;
			plan[Call::Write].setOutputsIn(directory, {io_faults::error(EIO)});
			{
				Scope scope(plan);
				CHECK(!performMoveOperation(ctx, paths, 6));
			}
			CHECK(!plan[Call::Write].consumed());
			CHECK(failed == 1 && !done && !bytes && entries(directory) == 2);
			CHECK(records.size() == 1 && records.front().error == diagnostics::Error::Exists);
			CHECK(records.front().destinationFile == "other.iso");
			CHECK(!performBufferedCopyOperation(ctx, paths));
			CHECK(records.size() == 2 && records.back().error == diagnostics::Error::Exists);
			CHECK(!done && failed == 2 && bytes == 6 && entries(directory) == 2);
			CHECK(readFile(paths.srcPath) == "source" && readFile(paths.destPath) == "other writer");
		}

		/** @brief Reproduce a late conflict after the initial check on the rename fast path. */
		void lateRenameConflict() {
			TempDir tmp;
			const auto src = tmp.path / "original.iso", dst = tmp.path / "other.iso";
			writeFile(src, "source");
			posix::Stat original{};
			CHECK(posix::stat(src.c_str(), &original) == 0 && !fs::exists(dst));
			std::vector<diagnostics::TransferRecord> records;
			std::atomic<std::size_t> done{0}, failed{0}, bytes{0};
			std::atomic<bool> ok{true};
			OperationContext ctx{
				.records = records,
				.completedTasks = &done,
				.failedTasks = &failed,
				.operationSuccessful = ok,
				.completedBytes = &bytes,
			};
			ctx.policy = {false, &original};
			const TransferPaths paths{src, dst, "", "original.iso", "", "other.iso"};
			writeFile(dst, "other writer");
			std::error_code ec;
			CHECK(!renameTransfer(ctx, paths, 6, ec));
			CHECK(ec == std::errc::file_exists);
			CHECK(!done && !bytes && records.empty());
			CHECK(readFile(src) == "source" && readFile(dst) == "other writer");
			std::vector<std::string> imports;
			std::mutex mutex;
			FileOperationProgress progress{bytes, done, failed, imports, mutex};
			ctx.progress = &progress;
			checkLateConflictReporting(ctx, paths);
			CHECK(imports == std::vector<std::string>(2, dst.string()));
			ctx.policy.overwrite = true;
			CHECK(renameTransfer(ctx, paths, 6, ec));
			CHECK(!ec);
			CHECK(done == 1 && bytes == 12 && !fs::exists(src) && readFile(dst) == "source");
		}

		/** @brief Reject an already modified source before any buffered writes. */
		void modifiedSourceBeforeCopy() {
			TempDir tmp;
			const auto src = tmp.path / "original.iso", dst = tmp.path / "other.iso";
			writeFile(src, "source");
			posix::Stat original{};
			CHECK(posix::stat(src.c_str(), &original) == 0);
			writeFile(src, "modified source");
			writeFile(dst, "previous");
			std::atomic<std::size_t> bytes{0}, done{0}, failed{0};
			std::atomic<bool> ok{true};
			std::vector<diagnostics::TransferRecord> records;
			OperationContext ctx{
				.records = records,
				.completedTasks = &done,
				.failedTasks = &failed,
				.operationSuccessful = ok,
				.completedBytes = &bytes,
			};
			ctx.policy = {true, &original};
			const TransferPaths paths{src, dst, "", "original.iso", "", "other.iso"};
			std::error_code ec;
			Plan plan;
			plan[Call::Write].setOutputsIn(tmp.path, {io_faults::error(EIO)});
			{
				Scope scope(plan);
				CHECK(!bufferedCopyWithProgress(src, dst, &bytes, ec, nullptr, ctx.policy));
				CHECK(ec == std::errc::io_error);
				CHECK(!performMoveOperation(ctx, paths, 6));
			}
			CHECK(!plan[Call::Write].consumed());
			CHECK(!bytes && !done && failed == 1 && entries(tmp.path) == 2);
			CHECK(readFile(src) == "modified source" && readFile(dst) == "previous");
		}

		enum class Change { Grow, Shrink, Replace, Rewrite, Destination, SourceLink };
		thread_local fs::path raceSource, raceDestination;
		thread_local Change change;

		/** @brief Change one path between a real short write and its retry. */
		void changeDuringCopy() {
			if (change == Change::Destination) {
				writeFile(raceDestination, "other writer");
				return;
			}
			if (change == Change::SourceLink) {
				fs::rename(raceSource, raceSource.string() + ".original");
				fs::create_symlink(raceSource.string() + ".original", raceSource);
				return;
			}
			if (change == Change::Replace) {
				fs::rename(raceSource, raceSource.string() + ".original");
			}
			const auto time = change == Change::Rewrite ? fs::last_write_time(raceSource) : fs::file_time_type{};
			const auto size = change == Change::Grow ? 65537 : change == Change::Shrink ? 123 : 65536;
			writeFile(raceSource, std::string(size, 'r'));
			if (change == Change::Rewrite) {
				fs::last_write_time(raceSource, time - std::chrono::seconds(2));
			}
		}

		/** @brief Keep both the changed source and old or concurrently created destination. */
		void transferRace(const fs::path& dir, FileOperation op, Change scenario) {
			TempDir tmp;
			raceSource = tmp.path / "original.iso";
			raceDestination = dir / raceSource.filename();
			change = scenario;
			const auto payload = transferPayload();
			writeFile(raceSource, payload);
			const bool overwrite = scenario != Change::Destination;
			if (overwrite) {
				writeFile(raceDestination, "previous");
			}
			Plan plan;
			plan[Call::Write].setOutputsIn(dir, {io_faults::shortTransfer(1024), io_faults::observeBefore(changeDuringCopy)});
			Outcome result{};
			{
				Scope scope(plan);
				result = transfer(raceSource, dir.string(), op, overwrite);
			}
			CHECK(plan[Call::Write].consumed());
			CHECK(!result.done && result.failed == 1);
			CHECK_EQ(result.imported, scenario == Change::Destination ? 1u : 0u);
			CHECK(entries(dir) == 1);
			CHECK_EQ(readFile(raceDestination), overwrite ? "previous" : "other writer");
			if (scenario == Change::SourceLink) {
				CHECK(fs::is_symlink(raceSource) && readFile(raceSource) == payload);
				CHECK(readFile(raceSource.string() + ".original") == payload);
				const auto retry = transfer(raceSource, dir.string(), op, true);
				CHECK(!retry.done && retry.failed == 1 && fs::is_symlink(raceSource));
				CHECK(readFile(raceDestination) == "previous");
				fs::remove(raceDestination);
				return;
			}
			const auto retained = readFile(raceSource);
			if (overwrite) {
				CHECK(!retained.empty() && retained == std::string(retained.size(), 'r'));
			} else {
				CHECK_EQ(retained, payload);
			}
			const auto retry = transfer(raceSource, dir.string(), op, true);
			CHECK(retry.done == 1 && !retry.failed && readFile(raceDestination) == retained);
			CHECK(fs::exists(raceSource) == (op == FileOperation::Copy));
			fs::remove(raceDestination);
		}

		/** @brief Exercise fallbacks after the initial destination check has already succeeded. */
		void transferRaces(const fs::path& dir, FileOperation op) {
			for (auto scenario : {Change::Grow, Change::Shrink, Change::Replace, Change::Rewrite, Change::Destination, Change::SourceLink}) {
				transferRace(dir, op, scenario);
			}
		}

		/**
		 * @brief A move across filesystems must keep its source when the copy fails.
		 * Skipped, with a message, when /dev/shm is not a second filesystem.
		 */
		bool crossDeviceMoves() {
			TempDir tmp;
			posix::Stat here{}, shm{};
			CHECK(posix::stat(tmp.path.c_str(), &here) == 0);
			if (posix::stat("/dev/shm", &shm) != 0 || shm.st_dev == here.st_dev) {
				return false;
			}
			std::string pattern = "/dev/shm/isocmd-fault-XXXXXX";
			if (!posix::mkdtemp(pattern.data())) {
				return false;
			}
			struct Cleanup {
				fs::path path;
				~Cleanup() { std::error_code ec; fs::remove_all(path, ec); }
			} remote{pattern};
			transferRaces(remote.path, FileOperation::Move);
			for (const auto& fault : faults()) {
				const auto src = tmp.path / "source.iso";
				const auto payload = transferPayload();
				writeFile(src, payload);
				fs::remove(remote.path / "source.iso");
				Plan plan;
				setFault(plan, fault, remote.path);
				Outcome result{};
				{
					Scope scope(plan);
					result = transfer(src, remote.path.string(), FileOperation::Move);
				}
				CHECK(plan[fault.call].consumed());
				if (fault.succeeds) {
					CHECK(result.done == 1 && result.failed == 0 && !fs::exists(src));
					CHECK(readFile(remote.path / "source.iso") == payload);
				} else {
					CHECK(result.done == 0 && result.failed == 1 && result.imported == 0);
					CHECK(readFile(src) == payload && entries(remote.path) == 0);
				}
			}
			return true;
		}
	} // namespace

	/** @brief Fail the writes and closes of copy and move destinations. */
	void transferIoFailures() {
		TempDir dir;
		lateRenameConflict();
		modifiedSourceBeforeCopy();
		transferRaces(dir.path, FileOperation::Copy);
		for (const auto& fault : faults()) {
			try {
				copyCase(fault, false);
				copyCase(fault, true);
				if (!fault.succeeds) {
					multiMoveOneFails(fault);
				}
			} catch (const std::exception& e) {
				throw std::runtime_error(std::format("{}: {}", fault.name, e.what()));
			}
		}
		if (!crossDeviceMoves()) {
			std::cout << "SKIP: cross-device move failures (/dev/shm is not a separate filesystem)\n";
		}
		clearGlobalVerboseSets();
	}
} // namespace isocmd_tests
