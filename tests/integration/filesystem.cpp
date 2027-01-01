// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file filesystem.cpp
 * @brief Checks real file operations, failure cleanup and directory traversal on temporary fixtures.
 */

#include "../common/testHarness.h"

import isocmd.backend.ops.cpMvRm.engine;
import isocmd.backend.infra.cancellation;
import isocmd.backend.ops.shared.results;
import isocmd.backend.ops.shared.diagnostics;
import isocmd.frontend.util.display.diagnostics;
import isocmd.frontend.util.display.themes;
import isocmd.backend.database.storage;
import isocmd.backend.search.isoTraversal;
import isocmd.backend.search.reporting;

namespace isocmd_tests {
	/**
	 * @brief Exercise copy error reporting and cleanup for failed destinations.
	 */
	static void checkCopyFailures(const fs::path& directory, const fs::path& src, const fs::path& dst, const std::string& payload, std::atomic<std::size_t>& bytes) {
		std::error_code ec;
		CHECK(!bufferedCopyWithProgress(directory/"missing", dst, &bytes, ec) && ec);
		CHECK(!fs::exists(dst) && copyPartials(dst.parent_path()).empty());
		// Rename failure after copying must preserve both source and existing directory.
		fs::create_directory(dst); writeFile(dst/"keep", "sentinel"); ec.clear();
		CHECK(!bufferedCopyWithProgress(src, dst, nullptr, ec) && ec);
		CHECK(readFile(src) == payload && readFile(dst/"keep") == "sentinel" && copyPartials(dst.parent_path()).empty());
	}

	/**
	 * @brief Check source removal and the resulting destination files.
	 */
	static void checkMoveAndDelete(OperationContext& ctx, const fs::path& dst, const fs::path& moved, const std::string& payload, const std::atomic<std::size_t>& done, const std::atomic<std::size_t>& failed, const std::atomic<std::size_t>& bytes, const std::atomic<bool>& ok) {
		posix::Stat before{}, after{};
		CHECK(posix::lstat(dst.c_str(), &before) == 0);
		CHECK(before.st_uid == posix::geteuid());
		CHECK(performMoveOperation(ctx, {dst, moved, "test", "copy.iso", "test/", "moved.iso"}, payload.size()));
		CHECK(posix::lstat(moved.c_str(), &after) == 0);
		CHECK(after.st_uid == before.st_uid && after.st_gid == before.st_gid);
		CHECK(!fs::exists(dst) && readFile(moved) == payload && done == 2 && bytes == 2*payload.size());
		performDeleteOperation(ctx, moved, "test", "moved.iso", payload.size());
		CHECK(!fs::exists(moved) && done == 3 && bytes == 3*payload.size());
		performDeleteOperation(ctx, moved, "test", "moved.iso", payload.size());
		CHECK(failed == 1 && !ok && bytes == 3*payload.size());
	}

	/** @brief Check two mixed batches and an incomplete tail without touching disk. */
	static void checkTransferBatches() {
		clearGlobalVerboseSets();
		std::vector<diagnostics::TransferRecord> records;
		std::atomic<std::size_t> done{0}, failed{0};
		std::atomic<bool> ok{true};
		OperationContext ctx{
			.records = records,
			.completedTasks = &done,
			.failedTasks = &failed,
			.operationSuccessful = ok,
		};
		const auto& published = verboseResults.view().transferRecords;
		for (int i = 1; i <= 103; ++i) {
			const auto name = std::to_string(i) + ".iso";
			logOperationResult(ctx, {{}, {}, "test", name, "out/", name}, i % 2 == 1, {});
			CHECK(records.size() == static_cast<std::size_t>(i % 50));
			CHECK(published.size() + records.size() == static_cast<std::size_t>(i));
		}
		ctx.flush();
		ctx.flush();
		CHECK(records.empty() && published.size() == 103);
		CHECK(done == 52 && failed == 51 && !ok);
		for (std::size_t i = 0; i < published.size(); ++i) {
			CHECK(published[i].sourceFile == std::to_string(i + 1) + ".iso");
		}
		clearGlobalVerboseSets();
	}

	/**
	 * @brief Check abbreviated source and destination labels in transfer errors.
	 */
	static void checkCompactTransferErrors() {
		std::unordered_set<std::string> successes, errors;
		std::vector<diagnostics::TransferRecord> records;

		std::atomic<std::size_t> done{0}, failed{0}; std::atomic<bool> ok{true};
		OperationContext ctx{
			.records = records,
			.completedTasks = &done,
			.failedTasks = &failed,
			.operationSuccessful = ok,
		};
		const std::pair<std::errc, std::string_view> cases[] = {
			{std::errc::permission_denied, "NoAccess"},
			{std::errc::no_such_file_or_directory, "MissingFile"},
			{std::errc::no_space_on_device, "NoSpace"},
			{std::errc::io_error, "Failed"}
		};
		const auto colors = getTheme();
		for (const auto& [code, status] : cases) {
			logOperationResult(ctx, {{}, {}, "test", "source.iso", "test/", "dest.iso"},
			                   false, std::make_error_code(code));
			for (const auto& record : records) {
				(record.outcome == diagnostics::Outcome::Completed ? successes : errors).insert(formatTransferDiagnostic(record));
			}
			const auto suffix = std::string(colors.label) + ": " +
				std::string(status == "MissingFile" ? colors.missing : colors.failure) +
				std::string(status) + std::string(UI::Palette::BoldReset);
			CHECK(std::any_of(errors.begin(), errors.end(), [&](const auto& msg) {
				return msg.ends_with(suffix) && !msg.contains('\n');
			}));
		}
		CHECK(successes.empty() && errors.size() == std::size(cases) &&
			done == 0 && failed == std::size(cases) && !ok);
	}

	/**
	 * @brief A valid destination may leave too little room for a full temporary pathname.
	 */
	static void checkLongCopyPath() {
		TempDir tmp;
		const auto src = tmp.path / "a.iso";
		writeFile(src, "long path payload");
		auto dir = tmp.path;
		constexpr std::size_t target = 4078;
		while (target - dir.native().size() > 201) {
			dir /= std::string(199, 'd');
		}
		dir /= std::string(target - dir.native().size() - 1, 'e');
		fs::create_directories(dir);

		const auto dst = dir / src.filename();
		CHECK(dst.native().size() == 4084);
		std::error_code ec;
		CHECK(bufferedCopyWithProgress(src, dst, nullptr, ec));
		CHECK(readFile(dst) == "long path payload" && copyPartials(dir).empty());
		writeFile(src, "replacement");
		CHECK(bufferedCopyWithProgress(src, dst, nullptr, ec));
		CHECK(readFile(dst) == "replacement" && copyPartials(dir).empty());

		const auto blocked = dir / "blocked.iso";
		fs::create_directory(blocked);
		CHECK(!bufferedCopyWithProgress(src, blocked, nullptr, ec));
		CHECK(ec && fs::is_directory(blocked) && copyPartials(dir).empty());
		CHECK(readFile(src) == "replacement");
	}

	/** @brief Verify structured diagnostics for successful, missing and blocked removals. */
	static void checkRemovalDiagnostics(const VerboseSets& results) {
		CHECK(results.operationCompleted.empty() && results.operationFailed.empty());
		CHECK(results.transferRecords.size() == 3);
		using namespace diagnostics;
		const auto& success = results.transferRecords[0];
		CHECK(success.kind == Kind::Removal && success.outcome == Outcome::Completed && success.error == Error::None);
		CHECK(success.sourceFile == "source.iso" && success.destinationDir.empty() && success.destinationFile.empty());
		CHECK(formatTransferDiagnostic(success).contains(": Deleted"));
		CHECK(results.transferRecords[1].kind == Kind::Validation && results.transferRecords[1].error == Error::MissingFile);
		CHECK(results.transferRecords[2].kind == Kind::Removal && results.transferRecords[2].error == Error::Failed);
	}

	/** @brief Check source lookup errors before any file operation can run. */
	static void checkSourceStatErrors() {
		TempDir tmp;
		const auto hidden = tmp.path / "private";
		const auto loop = tmp.path / "loop.iso";
		fs::create_directory(hidden);
		writeFile(hidden / "file.iso", "keep");
		writeFile(tmp.path / "regular", "file");
		fs::create_symlink(loop, loop);
		std::vector<std::string> sources{(hidden / "file.iso").string(),
			(tmp.path / "regular/file.iso").string(), loop.string()};
		std::atomic<std::size_t> bytes{0}, done{0}, failed{0};
		std::vector<std::string> paths;
		std::mutex mutex;
		FileOperationOptions options{sources, {}, FileOperation::Remove};
		FileOperationProgress progress{bytes, done, failed, paths, mutex, nullptr};
		clearGlobalVerboseSets();
		fs::permissions(hidden, fs::perms::none);
		executeFileOperationChunk(options, {1, 2, 3}, progress);
		fs::permissions(hidden, fs::perms::owner_all);
		const auto& records = verboseResults.view().transferRecords;
		CHECK(records.size() == 3 && failed == 3 && done == 0);
		CHECK(records[0].error == diagnostics::Error::NoAccess);
		CHECK(records[1].error == diagnostics::Error::MissingFile);
		CHECK(records[2].error == diagnostics::Error::Failed);
		CHECK(readFile(hidden / "file.iso") == "keep" && fs::is_symlink(loop));
		clearGlobalVerboseSets();
	}

	/** @brief Verify removal batch diagnostics, accounting and filesystem effects. */
	static void checkStructuredRemoval() {
		TempDir tmp;
		const auto src = tmp.path / "source.iso";
		const auto missing = tmp.path / "missing.iso";
		const auto blocked = tmp.path / "blocked.iso";
		writeFile(src, "payload");
		fs::create_directory(blocked);
		writeFile(blocked / "keep", "sentinel");
		std::vector<std::string> sources{src.string(), missing.string(), blocked.string()};
		std::atomic<std::size_t> bytes{0}, done{0}, failed{0}, cancelled{0};
		std::vector<std::string> paths;
		std::mutex mutex;
		FileOperationOptions options{sources, {}, FileOperation::Remove};
		FileOperationProgress progress{bytes, done, failed, paths, mutex, &cancelled};
		clearGlobalVerboseSets();
		executeFileOperationChunk(options, {1, 2, 3}, progress);
		CHECK(done == 1 && failed == 2 && cancelled == 0 && bytes == 7);
		CHECK(!fs::exists(src) && readFile(blocked / "keep") == "sentinel" && paths.empty());
		const auto& results = verboseResults.view();
		checkRemovalDiagnostics(results);
		clearGlobalVerboseSets();
		writeFile(src, "payload");
		GlobalState::g_operationCancelled.store(true);
		executeFileOperationChunk(options, {1}, progress);
		GlobalState::g_operationCancelled.store(false);
		CHECK(fs::exists(src) && done == 1 && failed == 3 && cancelled == 1 && bytes == 7);
		CHECK(results.transferRecords.size() == 1);
		CHECK(results.transferRecords[0].kind == diagnostics::Kind::Removal && results.transferRecords[0].error == diagnostics::Error::Cancelled);
		clearGlobalVerboseSets();
	}

	/**
	 * @brief Exercise copy, move, delete and failure cleanup.
	 */
	void filesystemOperations() {
		TempDir tmp;
		const auto src = tmp.path / "source.iso", dst = tmp.path / "copy.iso", moved = tmp.path / "moved.iso";
		std::string payload(4*1024*1024+37, '\0');
		for (std::size_t i = 0; i<payload.size(); ++i) {
			payload[i] = static_cast<char>(i % 251);
		}
		writeFile(src, payload); writeFile(dst, "old");
		std::unordered_set<std::string> successes, errors;
		std::vector<diagnostics::TransferRecord> records;

		std::atomic<std::size_t> done{0}, failed{0}, bytes{0}; std::atomic<bool> ok{true};
		OperationContext ctx{
			.records = records,
			.completedTasks = &done,
			.failedTasks = &failed,
			.operationSuccessful = ok,
			.completedBytes = &bytes,
		};
		CHECK(performBufferedCopyOperation(ctx, {src, dst, "test", "source.iso", "test/", "copy.iso"}));
		CHECK(readFile(src) == payload && readFile(dst) == payload && copyPartials(dst.parent_path()).empty());
		CHECK(done == 1 && failed == 0 && bytes == payload.size() && ok);
		checkMoveAndDelete(ctx, dst, moved, payload, done, failed, bytes, ok);
		for (const auto& record : records) {
			(record.outcome == diagnostics::Outcome::Completed ? successes : errors).insert(formatTransferDiagnostic(record));
		}
		CHECK(successes.size() == 3 && errors.size() == 1);
		CHECK(errors.begin()->contains(std::string(getTheme().label) + ": " +
		          std::string(getTheme().missing) + "MissingFile") && !errors.begin()->contains('\n'));
		checkCopyFailures(tmp.path, src, dst, payload, bytes);
		checkTransferBatches();
		checkCompactTransferErrors();
		checkLongCopyPath();
		checkStructuredRemoval();
		checkSourceStatErrors();
	}

	struct TransferResult {
		std::size_t done, failed, cancelled, bytes;
		std::vector<std::string> paths;
	};

	/**
	 * @brief Run a copy or move fixture and collect its resulting state.
	 */
	static TransferResult runTransfer(const fs::path& src, const std::vector<fs::path>& dirs,
		bool overwrite = false, bool cancel = false, bool isMove = true) {
		std::vector<std::string> sources{src.string()};
		std::string destinations;
		for (const auto& dir : dirs) {
			if (!destinations.empty()) {
				destinations += ';';
			}
			destinations += dir.string();
		}
		std::atomic<std::size_t> bytes{0}, done{0}, failed{0}, cancelled{0};
		std::vector<std::string> paths; std::mutex mutex;
		FileOperationOptions options{sources, destinations, isMove ? FileOperation::Move : FileOperation::Copy, overwrite};
		FileOperationProgress progress{bytes, done, failed, paths, mutex, &cancelled};
		clearGlobalVerboseSets();
		GlobalState::g_operationCancelled.store(cancel);
		executeFileOperationChunk(options, {1}, progress);
		GlobalState::g_operationCancelled.store(false);
		{
			const auto& results = verboseResults.view();
			CHECK(results.operationCompleted.empty() && results.operationFailed.empty());
			CHECK(results.transferRecords.size() == done.load() + failed.load());
			std::size_t completedRecords = 0, failedRecords = 0, cancelledRecords = 0;
			for (const auto& record : results.transferRecords) {
				CHECK(record.sourceFile == src.filename().string());
				CHECK((record.outcome == diagnostics::Outcome::Completed) == (record.error == diagnostics::Error::None));
				CHECK(!formatTransferDiagnostic(record).empty());
				if (record.kind == diagnostics::Kind::RetainedSource) {
					CHECK(isMove && record.error == diagnostics::Error::RemoveSource);
					CHECK(record.outcome == diagnostics::Outcome::Failed);
					++completedRecords;
				} else if (record.outcome == diagnostics::Outcome::Completed) {
					++completedRecords;
				} else {
					++failedRecords;
				}
				if (record.error == diagnostics::Error::Cancelled) {
					++cancelledRecords;
				}
			}
			CHECK(completedRecords == done.load() && failedRecords == failed.load());
			CHECK(cancelledRecords == cancelled.load());
		}
		clearGlobalVerboseSets();
		return {done.load(), failed.load(), cancelled.load(), bytes.load(), std::move(paths)};
	}

	/**
	 * @brief Check database import when the destination already contains an ISO.
	 */
	static void checkExistingDestinationImport(bool isMove) {
		TempDir tmp;
		const auto src = tmp.path/"source;image.iso", dir = tmp.path/"dest";
		fs::create_directory(dir);
		const auto dst = dir/src.filename();
		writeFile(src, "new"); writeFile(dst, "existing");
		const auto conflict = runTransfer(src, {dir}, false, false, isMove);
		CHECK(conflict.done == 0 && conflict.failed == 1 && conflict.cancelled == 0 && conflict.bytes == 0);
		CHECK(conflict.paths == std::vector<std::string>{dst.string()});
		CHECK(readFile(src) == "new" && readFile(dst) == "existing");
		const auto cancelled = runTransfer(src, {dir}, false, true, isMove);
		CHECK(cancelled.done == 0 && cancelled.paths.empty());
		CHECK(readFile(src) == "new" && readFile(dst) == "existing");
		const auto overwrite = runTransfer(src, {dir}, true, false, isMove);
		CHECK(overwrite.done == 1 && overwrite.failed == 0 && overwrite.paths == std::vector<std::string>{dst.string()});
		CHECK(readFile(dst) == "new" && fs::exists(src) == !isMove);
	}

	/**
	 * @brief Verify that unsuccessful transfers do not add invalid paths to the database.
	 */
	static void checkExcludedDestinationImports(bool isMove) {
		TempDir tmp;
		const auto src = tmp.path/"source.iso", dir = tmp.path/"dest";
		fs::create_directory(dir);
		const auto dst = dir/src.filename();
		writeFile(src, "new");
		fs::create_directory(dst);
		CHECK(runTransfer(src, {dir}, false, false, isMove).paths.empty());
		CHECK(runTransfer(src, {dir}, true, false, isMove).paths.empty());
		CHECK(fs::is_directory(dst) && readFile(src) == "new");
		fs::remove(dst);
		const auto target = tmp.path/"other.iso";
		writeFile(target, "existing");
		fs::create_symlink(target, dst);
		CHECK(runTransfer(src, {dir}, false, false, isMove).paths.empty());
		CHECK(fs::is_symlink(dst) && readFile(target) == "existing");
		CHECK(runTransfer(src, {tmp.path}, false, false, isMove).paths.empty());
		fs::remove(dst);
		writeFile(dst, "existing"); fs::remove(src);
		CHECK(runTransfer(src, {dir}, false, false, isMove).paths.empty());
		CHECK(readFile(dst) == "existing");
	}

	/**
	 * @brief Compare database entries with the successful and skipped destinations in a mixed batch.
	 */
	static void checkMixedDestinationImports() {
		TempDir tmp;
		const auto src = tmp.path/"source;image.iso", a = tmp.path/"a", b = tmp.path/"b", c = tmp.path/"c";
		for (const auto& dir : {a, b, c}) {
			fs::create_directory(dir);
		}
		writeFile(src, "new"); writeFile(b/src.filename(), "existing");
		fs::create_directory(c/src.filename());
		const auto result = runTransfer(src, {a, b, c}, false, false, false);
		CHECK(result.done == 1 && result.failed == 2 && result.bytes == 3);
		CHECK(result.paths == (std::vector<std::string>{(a/src.filename()).string(), (b/src.filename()).string()}));
		CHECK(readFile(src) == "new" && readFile(a/src.filename()) == "new" && readFile(b/src.filename()) == "existing");
	}

	/**
	 * @brief Preserve an unrelated partial file on success, failed publication
	 * and overwrite, including a symlink pointing at the input.
	 */
	static void checkPartialFilePreservation() {
		TempDir tmp;
		const auto src = tmp.path/"source.iso", dir = tmp.path/"dest";
		const auto dst = dir/src.filename(), partial = dir/"source.iso.part";
		fs::create_directory(dir);
		writeFile(src, "new");
		writeFile(partial, "unfinished");
		const auto copy = runTransfer(src, {dir}, false, false, false);
		CHECK(copy.done == 1 && readFile(dst) == "new");
		CHECK(fs::exists(partial) && readFile(partial) == "unfinished");

		fs::remove(dst);
		fs::create_directory(dst);
		const auto failed = runTransfer(src, {dir}, true, false, false);
		CHECK(failed.failed == 1 && failed.paths.empty() && fs::is_directory(dst));
		CHECK(readFile(partial) == "unfinished");
		CHECK(std::ranges::distance(fs::directory_iterator(dir)) == 2);

		fs::remove(dst);
		fs::remove(partial);
		fs::create_symlink(src, partial);
		writeFile(dst, "old");
		const auto overwrite = runTransfer(src, {dir}, true, false, false);
		CHECK(overwrite.done == 1 && readFile(dst) == "new");
		CHECK(fs::is_symlink(partial) && readFile(src) == "new");
		CHECK(std::ranges::distance(fs::directory_iterator(dir)) == 2);
	}

	/** @brief Directory locks held by other tools must not delay a copy. */
	static void checkLockedDirectory(const fs::path& src, const fs::path& dir) {
		ReadFd guard(dir);
		const int locked = posix::flock(guard.fd, posix::kLOCK_SH);
		if (locked != 0 && posix::error() == posix::kEOPNOTSUPP) {
			return;
		}
		CHECK(locked == 0);
		auto copy = std::async(std::launch::async, [&] {
			std::error_code ec;
			return bufferedCopyWithProgress(src, dir / "locked.iso", nullptr, ec);
		});
		const auto status = copy.wait_for(std::chrono::seconds(5));
		const int unlocked = posix::flock(guard.fd, posix::kLOCK_UN);
		CHECK(unlocked == 0 && status == std::future_status::ready);
		CHECK(copy.get() && readFile(dir / "locked.iso") == "new");
	}

	/** @brief Preserve unmarked files, symlinks and hardlinks in both naming schemes. */
	static void checkCopyTempRecovery() {
		TempDir tmp;
		const auto src = tmp.path/"source.iso", dir = tmp.path/"dest";
		fs::create_directory(dir);
		writeFile(src, "new");
		const auto legacy = dir/".isocmd-copy-v2-1.part", unrelated = dir/".isocmd-copy-v3-2.part";
		const auto link = dir/".isocmd-copy-v3-3.part", hard = dir/".isocmd-copy-v3-4.part";
		writeFile(legacy, "legacy");
		writeFile(unrelated, "unrelated");
		fs::create_symlink(src, link);
		fs::create_hard_link(src, hard);
		CHECK(runTransfer(src, {dir}, true, false, false).done == 1);
		checkLockedDirectory(src, dir);
		CHECK(readFile(legacy) == "legacy" && readFile(unrelated) == "unrelated");
		CHECK(fs::is_symlink(link) && fs::equivalent(src, hard));
		CHECK(readFile(src) == "new" && readFile(dir/src.filename()) == "new");
	}

	/**
	 * @brief Exercise copy/move database destination eligibility.
	 */
	void transferDestinationImports() {
		checkPartialFilePreservation();
		checkCopyTempRecovery();
		for (bool isMove : {false, true}) {
			checkExistingDestinationImport(isMove);
			checkExcludedDestinationImports(isMove);
		}
		checkMixedDestinationImports();
	}

	/**
	 * @brief Read the filesystem identity used to verify a move.
	 */
	static posix::Stat moveStat(const fs::path& path) {
		posix::Stat st{};
		CHECK(posix::lstat(path.c_str(), &st) == 0);
		return st;
	}

	/**
	 * @brief Verify the final rename and preceding copies on a common filesystem.
	 */
	static void checkSameDeviceMultiMove(std::size_t count) {
		TempDir tmp;
		const auto src = tmp.path/"source.iso";
		const std::string payload = "multi-destination payload";
		writeFile(src, payload);
		const auto original = moveStat(src);
		std::vector<fs::path> dirs;
		for (std::size_t i = 0; i < count; ++i) {
			dirs.push_back(tmp.path/std::to_string(i));
			fs::create_directory(dirs.back());
		}
		writeFile(dirs.front()/"source.iso.part", "unfinished");
		const auto result = runTransfer(src, dirs);
		CHECK(readFile(dirs.front()/"source.iso.part") == "unfinished");
		fs::remove(dirs.front()/"source.iso.part");
		CHECK(!fs::exists(src) && result.done == count && result.failed == 0 && result.cancelled == 0);
		CHECK(result.bytes == count * payload.size() && result.paths.size() == count);
		for (std::size_t i = 0; i < count; ++i) {
			const auto dst = dirs[i]/src.filename();
			CHECK(readFile(dst) == payload && copyPartials(dst.parent_path()).empty());
			const auto actual = moveStat(dst);
			CHECK(actual.st_dev == original.st_dev && (actual.st_ino == original.st_ino) == (i + 1 == count));
			CHECK(result.paths[i] == dst.string());
		}
	}

	/**
	 * @brief Check the result of retrying a partially completed move.
	 */
	static void checkMultiMoveRetry(const fs::path& src, const fs::path& a,
		const fs::path& b, const fs::path& c) {
		writeFile(src, "next");
		const auto failed = runTransfer(src, {a, b, c});
		CHECK(failed.done == 0 && failed.failed == 3 && failed.bytes == 0 && readFile(src) == "next");
		CHECK(failed.paths == (std::vector<std::string>{(a/src.filename()).string(), (b/src.filename()).string(), (c/src.filename()).string()}));
		const auto cancelled = runTransfer(src, {a, b, c}, true, true);
		CHECK(cancelled.done == 0 && cancelled.failed == 3 && cancelled.cancelled == 3 && cancelled.bytes == 0);
		CHECK(cancelled.paths.empty());
		CHECK(readFile(src) == "next" && readFile(c/src.filename()) == "old");
		const auto overwritten = runTransfer(src, {a, b, c}, true);
		CHECK(overwritten.done == 3 && overwritten.failed == 0 && overwritten.bytes == 12 && !fs::exists(src));
		for (const auto& dir : {a, b, c}) {
			CHECK(readFile(dir/src.filename()) == "next");
		}
	}

	/**
	 * @brief Verify the reported failures when some move destinations are invalid.
	 */
	static void checkMultiMoveErrors() {
		TempDir tmp;
		const auto src = tmp.path/"source.iso", a = tmp.path/"a", b = tmp.path/"b", c = tmp.path/"c";
		for (const auto& dir : {a, b, c}) {
			fs::create_directory(dir);
		}
		writeFile(src, "new"); writeFile(c/src.filename(), "old");
		const auto original = moveStat(src);
		const auto partial = runTransfer(src, {a, b, c});
		CHECK(!fs::exists(src) && partial.done == 2 && partial.failed == 1 && partial.bytes == 6);
		CHECK(partial.paths == (std::vector<std::string>{(a/src.filename()).string(), (c/src.filename()).string(), (b/src.filename()).string()}));
		CHECK(readFile(a/src.filename()) == "new" && readFile(b/src.filename()) == "new" && readFile(c/src.filename()) == "old");
		CHECK(moveStat(b/src.filename()).st_ino == original.st_ino);
		checkMultiMoveRetry(src, a, b, c);
	}

	/**
	 * @brief Verify source handling when the final rename fails.
	 */
	static void checkMultiMoveRenameFailure() {
		// The native test runner is unprivileged. A non-writable source
		// directory makes rename fail while still allowing buffered copies.
		if (posix::geteuid() == 0) {
			return;
		}
		TempDir tmp;
		const auto sourceDir = tmp.path/"source", a = tmp.path/"a", b = tmp.path/"b";
		for (const auto& dir : {sourceDir, a, b}) {
			fs::create_directory(dir);
		}
		const auto src = sourceDir/"source.iso";
		writeFile(src, "fallback");
		struct RestorePermissions {
			fs::path path;

			// Restore directory access after the failure case.
			~RestorePermissions() {
				std::error_code ec;
				fs::permissions(path, fs::perms::owner_all, fs::perm_options::add, ec);
			}
		} restore{sourceDir};
		fs::permissions(sourceDir, fs::perms::owner_read | fs::perms::owner_exec);
		const auto single = runTransfer(src, {a});
		CHECK(single.done == 1 && single.failed == 0 && single.bytes == 8);
		CHECK(single.paths == std::vector<std::string>{(a/src.filename()).string()});
		CHECK(readFile(src) == "fallback" && readFile(a/src.filename()) == "fallback");
		fs::remove(a/src.filename());
		const auto result = runTransfer(src, {a, b});
		// Both copies succeeded, but removing the source still fails just as
		// in the original multi-destination copy/remove implementation.
		CHECK(result.done == 2 && result.failed == 1 && result.bytes == 16 && result.paths.size() == 2);
		CHECK(readFile(src) == "fallback" && readFile(a/src.filename()) == "fallback" && readFile(b/src.filename()) == "fallback");
		CHECK(!fs::equivalent(src, a/src.filename()) && !fs::equivalent(src, b/src.filename()));
	}

	/**
	 * @brief Verify the outcome when a move names the same destination more than once.
	 */
	static void checkDuplicateMultiMoveDestinations() {
		TempDir tmp;
		const auto src = tmp.path/"source.iso", a = tmp.path/"a";
		fs::create_directory(a);
		writeFile(src, "duplicate");
		const auto result = runTransfer(src, {a, a, tmp.path});
		CHECK(result.done == 1 && result.failed == 2 && result.bytes == 9);
		CHECK(result.paths == (std::vector<std::string>{(a/src.filename()).string(), (a/src.filename()).string()}));
		CHECK(!fs::exists(src) && readFile(a/src.filename()) == "duplicate");
	}

	/** @brief Count each destination and retain the lookup error for each rejected source. */
	static void checkMultiDestinationLookupErrors() {
		TempDir tmp;
		const auto hidden = tmp.path/"private", a = tmp.path/"a", b = tmp.path/"b";
		fs::create_directory(hidden);
		fs::create_directory(a);
		fs::create_directory(b);
		writeFile(hidden/"file.iso", "keep");
		std::vector<std::string> sources{(tmp.path/"missing.iso").string(), (hidden/"file.iso").string()};
		const auto destinations = a.string() + ";" + b.string();
		for (auto operation : {FileOperation::Copy, FileOperation::Move}) {
			std::atomic<std::size_t> bytes{0}, done{0}, failed{0};
			std::vector<std::string> paths;
			std::mutex mutex;
			FileOperationProgress progress{bytes, done, failed, paths, mutex};
			clearGlobalVerboseSets();
			fs::permissions(hidden, fs::perms::none);
			executeFileOperationChunk({sources, destinations, operation}, {1, 2}, progress);
			fs::permissions(hidden, fs::perms::owner_all);
			const auto& records = verboseResults.view().transferRecords;
			CHECK(failed == 4 && records.size() == 4);
			CHECK(!done && !bytes && paths.empty());
			for (std::size_t i = 0; i < records.size(); ++i) {
				CHECK(records[i].error == (i < 2 ? diagnostics::Error::MissingFile : diagnostics::Error::NoAccess));
				CHECK(records[i].destinationDir == ((i % 2 ? b : a) / "").string());
			}
			CHECK(fs::is_empty(a) && fs::is_empty(b));
			CHECK(readFile(hidden/"file.iso") == "keep");
		}
		clearGlobalVerboseSets();
	}

	/** @brief A stale FIFO must fail before rename or a blocking stream open. */
	static void checkStaleFifo() {
		TempDir tmp;
		const auto src = tmp.path/"source.iso", dst = tmp.path/"dst";
		fs::create_directory(dst);
		CHECK(posix::mkfifo(src.c_str(), 0600) == 0);
		for (bool move : {true, false}) {
			const auto result = runTransfer(src, {dst}, false, false, move);
			CHECK(result.failed == 1 && result.done == 0 && result.bytes == 0 && result.paths.empty());
			CHECK(fs::is_fifo(src) && fs::is_empty(dst));
		}
	}

	/** @brief Reject stale source links in every operation without touching the link or target. */
	static void checkStaleFileLink() {
		TempDir tmp;
		const auto a = tmp.path/"a", b = tmp.path/"b", src = tmp.path/"source.iso";
		fs::create_directory(a);
		fs::create_directory(b);
		writeFile(tmp.path/"target.iso", "original");
		writeFile(a/"source.iso", "other");
		fs::create_symlink("target.iso", src);
		for (bool move : {false, true}) {
			const auto result = runTransfer(src, {a, b}, true, false, move);
			CHECK(result.failed == 2 && result.cancelled == 0 && result.done == 0 && result.bytes == 0 && result.paths.empty());
			CHECK(!fs::exists(b/"source.iso") && readFile(a/"source.iso") == "other");
		}
		std::vector<std::string> files{src.string()}, paths;
		std::atomic<std::size_t> bytes{0}, done{0}, failed{0};
		std::mutex mutex;
		FileOperationProgress progress{bytes, done, failed, paths, mutex};
		FileOperationOptions options{files, a.string(), FileOperation::Copy, true};
		protectTransferSources(options, {1});
		CHECK(options.protectedSources.size() == 1 && options.protectedSources.contains(fs::canonical(tmp.path)/src.filename()));
		executeFileOperationChunk({files, {}, FileOperation::Remove}, {1}, progress);
		CHECK(failed == 1 && !done && !bytes);
		CHECK(fs::read_symlink(src) == "target.iso" && readFile(src) == "original");
		std::error_code ec;
		CHECK(!bufferedCopyWithProgress(src, b/"source.iso", &bytes, ec));
		CHECK(ec && !bytes && fs::is_empty(b));
		clearGlobalVerboseSets();
	}

	/** @brief Keep independent destinations for a multiply linked regular source. */
	static void checkHardlinkMultiMove() {
		TempDir tmp;
		const auto src = tmp.path/"source.iso", target = tmp.path/"target.iso";
		const auto a = tmp.path/"a", b = tmp.path/"b";
		fs::create_directory(a);
		fs::create_directory(b);
		writeFile(target, "target");
		fs::create_hard_link(target, src);
		const auto result = runTransfer(src, {a, b}, true);
		CHECK(result.done == 2 && result.failed == 0 && !fs::exists(src) && readFile(target) == "target");
		for (const auto& dir : {a, b}) {
			const auto dst = dir/src.filename();
			CHECK(!fs::is_symlink(dst) && !fs::equivalent(dst, target) && readFile(dst) == "target");
		}
	}

	/**
	 * @brief Exercise move destinations that span different filesystems.
	 */
	static void checkMixedDeviceMultiMove() {
		TempDir tmp;
		const auto src = tmp.path/"source.iso", local = tmp.path/"local";
		fs::create_directory(local); writeFile(src, "mixed");
		const auto original = moveStat(src);
		posix::Stat shared{};
		if (posix::stat("/dev/shm", &shared) != 0 || shared.st_dev == original.st_dev) {
			return;
		}
		std::string pattern = "/dev/shm/isocmd-move-XXXXXX";
		if (!posix::mkdtemp(pattern.data())) {
			return;
		}
		struct Cleanup {
			fs::path path;

			// Remove the temporary filesystem artifacts created by the test.
			~Cleanup() { std::error_code ec; fs::remove_all(path, ec); }
		} remote{pattern};
		const auto result = runTransfer(src, {local, remote.path});
		CHECK(result.done == 2 && result.failed == 0 && result.bytes == 10 && !fs::exists(src));
		CHECK(result.paths.size() == 2 && result.paths.back() == (local/src.filename()).string());
		CHECK(moveStat(local/src.filename()).st_ino == original.st_ino);
		CHECK(readFile(remote.path/src.filename()) == "mixed" && readFile(local/src.filename()) == "mixed");
		// With no same-filesystem destination, both copies must still succeed.
		writeFile(src, "cross");
		const auto secondRemote = remote.path/"second";
		fs::create_directory(secondRemote);
		const auto cross = runTransfer(src, {remote.path, secondRemote}, true);
		CHECK(cross.done == 2 && cross.failed == 0 && cross.bytes == 10 && !fs::exists(src));
		CHECK(readFile(remote.path/src.filename()) == "cross" && readFile(secondRemote/src.filename()) == "cross");
	}

	/**
	 * @brief An alias must never count as a copy that permits removing the source.
	 */
	static void checkAliasedMoveDestinations() {
		TempDir tmp;
		const auto src = tmp.path/"source.iso", alias = tmp.path/"alias";
		const auto blocked = tmp.path/"blocked", valid = tmp.path/"valid";
		fs::create_directory_symlink(tmp.path, alias);
		fs::create_directories(blocked/src.filename());
		fs::create_directory(valid);
		writeFile(src, "keep");
		const auto original = moveStat(src);

		for (const auto& other : {tmp.path/".", blocked}) {
			const auto result = runTransfer(src, {alias, other}, true);
			CHECK(fs::exists(src) && readFile(src) == "keep");
			CHECK(moveStat(src).st_ino == original.st_ino);
			CHECK(result.done == 0 && result.failed == 2);
			CHECK(result.paths.empty());
			// A blocked rename fails after writing the temporary file.
			CHECK(result.bytes == (other == blocked ? 4u : 0u));
			CHECK(copyPartials(blocked).empty());
		}

		const auto mixed = runTransfer(src, {alias, valid}, true);
		CHECK(mixed.done == 1 && mixed.failed == 1 && mixed.bytes == 4);
		CHECK(mixed.paths == std::vector<std::string>{(valid/src.filename()).string()});
		CHECK(!fs::exists(src) && readFile(valid/src.filename()) == "keep");
	}

	/** @brief Check destination symlink rejection and replacement for copy or move. */
	static void checkSymlinkOverwriteTargets(bool move) {
		TempDir tmp;
		const auto src = tmp.path/"source.iso", dir = tmp.path/"dest";
		fs::create_directory(dir);
		writeFile(src, "keep");
		const auto dst = dir/src.filename();
		const auto target = tmp.path/"unrelated.iso";
		writeFile(target, "sentinel");
		fs::create_symlink(target, dst);
		const auto blocked = runTransfer(src, {dir}, false, false, move);
		CHECK(blocked.failed == 1 && !blocked.done);
		CHECK(fs::is_symlink(dst) && readFile(target) == "sentinel" && readFile(src) == "keep");
		CHECK(fs::remove(dst));
		fs::create_symlink(target, dst);
		const auto replaced = runTransfer(src, {dir}, true, false, move);
		CHECK(replaced.done == 1 && !replaced.failed);
		CHECK(!fs::is_symlink(dst) && readFile(dst) == "keep" && readFile(target) == "sentinel");
		if (move) { writeFile(src, "keep"); }
		CHECK(fs::remove(dst));
		fs::create_symlink(src, dst);
		const auto result = runTransfer(src, {dir}, true, false, move);
		CHECK(result.done == 1 && result.failed == 0 && result.paths.size() == 1);
		CHECK(!fs::is_symlink(dst) && readFile(dst) == "keep" && fs::exists(src) == !move);
		if (!move) {
			CHECK(!fs::equivalent(src, dst));
		}
	}

	/** @brief Check hard-link and directory aliases and reject stale source symlinks. */
	static void checkEquivalentOverwriteTargets() {
		TempDir tmp;
		const auto src = tmp.path/"source.iso", dir = tmp.path/"dest", alias = tmp.path/"alias";
		fs::create_directory(dir);
		writeFile(src, "keep");
		const auto dst = dir/src.filename();
		fs::create_hard_link(src, dst);
		CHECK(runTransfer(src, {dir}, true).failed == 1);
		CHECK(runTransfer(src, {dir}, true, false, false).done == 1);
		CHECK(!fs::equivalent(src, dst) && readFile(src) == "keep" && readFile(dst) == "keep");
		fs::create_directory_symlink(tmp.path, alias);
		CHECK(runTransfer(src, {alias}, true, false, false).failed == 1);
		fs::remove(src);
		fs::create_symlink(dst, src);
		for (bool move : {false, true}) {
			CHECK(runTransfer(src, {alias}, true, false, move).failed == 1);
			CHECK(runTransfer(src, {dir}, true, false, move).failed == 1);
			CHECK(fs::is_symlink(src) && readFile(src) == "keep");
		}
	}

	/** @brief Never overwrite another selected source, even through a directory alias. */
	static void checkSelectedSourceCollision(bool move) {
		TempDir tmp;
		const auto a = tmp.path/"a", b = tmp.path/"b", alias = tmp.path/"alias";
		fs::create_directory(a); fs::create_directory(b);
		fs::create_directory_symlink(b, alias);
		const auto first = a/"test.iso", second = b/"test.iso";
		writeFile(first, "first"); writeFile(second, "second");
		const std::vector<std::string> sources{first.string(), second.string()};
		FileOperationOptions options{sources, a.string() + ';' + alias.string(),
			move ? FileOperation::Move : FileOperation::Copy, true};
		protectTransferSources(options, {1, 2});
		std::atomic<std::size_t> bytes{0}, done{0}, failed{0};
		std::vector<std::string> paths; std::mutex mutex;
		FileOperationProgress progress{bytes, done, failed, paths, mutex};
		clearGlobalVerboseSets();
		GlobalState::g_operationCancelled.store(false);
		executeFileOperationChunk(options, {1, 2}, progress);
		CHECK(done == 0 && failed == 4 && bytes == 0 && paths.empty());
		CHECK(readFile(first) == "first" && readFile(second) == "second");
		clearGlobalVerboseSets();
	}

	/**
	 * @brief Exercise multi-destination move rename optimization.
	 */
	void multiDestinationMoves() {
		checkSelectedSourceCollision(false);
		checkSelectedSourceCollision(true);
		for (std::size_t count : {2, 3, 4}) {
			checkSameDeviceMultiMove(count);
		}
		checkAliasedMoveDestinations();
		checkSymlinkOverwriteTargets(false);
		checkSymlinkOverwriteTargets(true);
		checkEquivalentOverwriteTargets();
		checkMultiMoveErrors();
		checkMultiMoveRenameFailure();
		checkDuplicateMultiMoveDestinations();
		checkMultiDestinationLookupErrors();
		checkStaleFifo();
		checkStaleFileLink();
		checkHardlinkMultiMove();
		checkMixedDeviceMultiMove();
	}

	/** @brief Only matches visited before an inaccessible child survive. */
	static void checkTraversalDenial(const TempDir& tmp) {
		const auto blocked = tmp.path / "blocked";
		fs::create_directory(blocked);
		fs::permissions(blocked, fs::perms::none);
		std::vector<std::string> found;
		std::atomic<std::size_t> count{0};
		std::mutex mutex;
		std::vector<std::string> failures;
		discoverIsoFiles(tmp.path, found, count, mutex, -1, true,
			{.error = [&](std::string_view path, std::string_view) { failures.emplace_back(path); }});
		fs::permissions(blocked, fs::perms::owner_all);
		CHECK(failures == std::vector<std::string>{tmp.path.string()});
		// Enumeration order determines which files precede the failed directory.
		std::vector<std::string> expectedBeforeError;
		std::size_t visited = 0;
		for (const auto& entry : fs::recursive_directory_iterator(tmp.path)) {
			if (entry.path() == blocked) {
				break;
			}
			if (entry.is_regular_file()) {
				++visited;
				if (entry.path().extension() != ".txt") {
					expectedBeforeError.push_back(entry.path().string());
				}
			}
		}
		CHECK(found == expectedBeforeError && count == visited);
	}

	/**
	 * @brief Exercise directory traversal and depth.
	 */
	void directoryTraversal() {
		TempDir tmp; fs::create_directories(tmp.path/"nested/deeper");
		writeFile(tmp.path/"a.ISO", "a"); writeFile(tmp.path/"ignore.txt", "x");
		writeFile(tmp.path/"nested/b.iso", "b"); writeFile(tmp.path/"nested/deeper/c.iso", "c");
		fs::create_directory_symlink(tmp.path/"nested", tmp.path/"alias");
		checkTraversalDenial(tmp);
		CHECK(isValidDirectory(tmp.path.string()) && !isValidDirectory((tmp.path/"a.ISO").string()));
		for (int depth : {0, 1, -1}) {
			std::vector<std::string> files; std::unordered_set<std::string> errors;
			std::atomic<std::size_t> total{0}; std::mutex fm;
			const SearchCallbacks callbacks{.error = [&](std::string_view path, std::string_view) { errors.emplace(path); }};
			discoverIsoFiles(tmp.path, files, total, fm, depth, false, callbacks);
			std::vector<std::string> expected{(tmp.path/"a.ISO").string()};
			if (depth != 0) {
				expected.push_back((tmp.path/"nested/b.iso").string());
			}
			if (depth == -1) {
				expected.push_back((tmp.path/"nested/deeper/c.iso").string());
			}
			std::sort(files.begin(), files.end()); std::sort(expected.begin(), expected.end());
			CHECK(files == expected && errors.empty() && total == 0);
		}
	}
} // namespace isocmd_tests
