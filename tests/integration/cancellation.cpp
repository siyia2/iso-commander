// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cancellation.cpp
 * @brief Exercises SIGINT cancellation and recovery of filesystem operations.
 */

#include "../common/testHarness.h"

import isocmd.frontend.util.terminal.control;
import isocmd.backend.infra.cancellation;
import isocmd.backend.ops.cpMvRm.engine;
import isocmd.backend.ops.shared.results;
import isocmd.backend.ops.shared.diagnostics;
import isocmd.frontend.util.display.diagnostics;
import isocmd.frontend.util.display.themes;
import isocmd.backend.search.isoTraversal;
import isocmd.backend.search.reporting;

namespace isocmd_tests {
	/** @brief Check cancelled move and removal outcomes and rendered diagnostics. */
	static void checkCancelledMoveAndDelete(const fs::path& src, const fs::path& dst, std::atomic<std::size_t>& bytes) {
		std::unordered_set<std::string> successes, errors;
		std::vector<diagnostics::TransferRecord> records;
		std::atomic<bool> ok{true};
		std::atomic<std::size_t> done{0}, failed{0}, cancelled{0};
		OperationContext ctx{
			.records = records,
			.completedTasks = &done,
			.failedTasks = &failed,
			.operationSuccessful = ok,
			.completedBytes = &bytes,
			.cancelledTasks = &cancelled,
		};
		CHECK(!performMoveOperation(ctx, {src, dst, "test", "source.iso", "test/", "dest.iso"}, 6));
		performDeleteOperation(ctx, src, "test", "source.iso", 6);
		CHECK(readFile(src) == "source" && readFile(dst) == "sentinel" && failed == 2 && cancelled == 2 && done == 0 && !ok);
		for (const auto& record : records) {
			(record.outcome == diagnostics::Outcome::Completed ? successes : errors).insert(formatTransferDiagnostic(record));
		}
		CHECK(errors.size() == 2 && successes.empty());
		for (const auto& error : errors) {
			CHECK(error.contains(std::string(resolveVerboseTheme().label) + ": " +
			          std::string(getCpMvRmColors().error_label) + "Cancelled") && !error.contains('\n'));
		}
	}

	/**
	 * @brief Exercise SIGINT cancellation and recovery.
	 */
	void cancellation() {
		struct Restore {
			posix::SignalAction previous{};
			bool flag = GlobalState::g_operationCancelled.exchange(false);

			// Save the operation state that this test changes.
			Restore() {
				CHECK(posix::sigaction(posix::kSIGINT, nullptr, &previous) == 0);
			}

			// Restore the state saved before the fixture ran.
			~Restore() {
				posix::sigaction(posix::kSIGINT, &previous, nullptr); GlobalState::g_operationCancelled = flag;
			}
		} restore;
		TempDir tmp; const auto src = tmp.path/"source.iso", dst = tmp.path/"dest.iso";
		writeFile(src, "source"); writeFile(dst, "sentinel");
		setupSignalHandlerCancellations(); CHECK(std::raise(posix::kSIGINT) == 0); CHECK(GlobalState::g_operationCancelled);
		std::atomic<std::size_t> bytes{0}; std::error_code ec;
		CHECK(!bufferedCopyWithProgress(src, dst, &bytes, ec));
		CHECK(ec == std::errc::operation_canceled && bytes == 0 && readFile(dst) == "sentinel" && copyPartials(dst.parent_path()).empty());
		checkCancelledMoveAndDelete(src, dst, bytes);
		std::vector<std::string> files; std::size_t scanCancellations = 0; std::mutex fm;
		const SearchCallbacks callbacks{.cancelled = [&] { ++scanCancellations; }};
		discoverIsoFiles(tmp.path, files, bytes, fm, -1, false, callbacks);
		CHECK(files.empty() && scanCancellations == 1);
		GlobalState::g_operationCancelled = false;
		ec.clear(); CHECK(bufferedCopyWithProgress(src, dst, &bytes, ec)); CHECK(readFile(dst) == "source" && bytes == 6);
	}

	/**
	 * @brief Supply input while a copy is in progress to exercise cancellation.
	 */
	static bool feedActiveCopy(int fd, const std::atomic<std::size_t>& bytes) {
		const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(10);
		std::string chunk(4*1024*1024, 'x'); std::size_t sent = 0;
		while (sent<chunk.size() && std::chrono::steady_clock::now()<deadline) {
			const auto n = posix::write(fd, chunk.data()+sent, chunk.size()-sent);
			if (n>0) {
				sent += static_cast<std::size_t>(n);
			} else if (n<0 && (posix::error() == posix::kEAGAIN || posix::error() == posix::kEINTR)) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} else {
				break;
			}
		}
		while (bytes.load() == 0 && std::chrono::steady_clock::now()<deadline) {
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return sent == chunk.size() && bytes.load() == chunk.size();
	}

	/**
	 * @brief Exercise active copy cancellation and recovery.
	 */
	void activeCancellation() {
		struct Restore {
			posix::SignalAction previous{};
			bool flag = GlobalState::g_operationCancelled.load();

			// Save the operation state that this test changes.
			Restore() {
				CHECK(posix::sigaction(posix::kSIGINT, nullptr, &previous) == 0); GlobalState::g_operationCancelled = false;
			}

			// Restore the state saved before the fixture ran.
			~Restore() {
				posix::sigaction(posix::kSIGINT, &previous, nullptr); GlobalState::g_operationCancelled = flag;
			}
		} restore;
		setupSignalHandlerCancellations();
		TempDir tmp; const auto fifo = tmp.path/"stream", dst = tmp.path/"destination.iso";
		const auto partial = tmp.path/"destination.iso.part";
		writeFile(partial, "unfinished");
		CHECK(posix::mkfifo(fifo.c_str(), 0600) == 0); writeFile(dst, "sentinel");
		std::atomic<std::size_t> bytes{0}; std::error_code ec; bool result = true;
		// FIFO producer supplies exactly one copy chunk and then keeps the pipe
		// open. Copy cannot finish successfully before SIGINT is delivered.
		std::jthread worker;

		struct Pipe {
			int fd;

			// Close the pipe descriptor used to coordinate cancellation.
			~Pipe() {
				if (fd >= 0) {
					posix::close(fd);
				}
			} } pipe{posix::open(fifo.c_str(), posix::kO_RDWR|posix::kO_NONBLOCK|posix::kO_CLOEXEC)};

		CHECK(pipe.fd >= 0);
		worker = std::jthread([&]{ result = bufferedCopyWithProgress(fifo, dst, &bytes, ec); });
		const bool active = feedActiveCopy(pipe.fd, bytes);
		const int raised = std::raise(posix::kSIGINT);
		posix::close(pipe.fd); pipe.fd = -1; worker.join();
		CHECK(active && raised == 0 && GlobalState::g_operationCancelled);
		CHECK(!result && ec == std::errc::operation_canceled && readFile(dst) == "sentinel");
		CHECK(fs::exists(partial) && readFile(partial) == "unfinished");
		CHECK(std::ranges::distance(fs::directory_iterator(tmp.path)) == 3);
		GlobalState::g_operationCancelled = false; const auto src = tmp.path/"regular.iso";
		writeFile(src, "recovered"); bytes = 0; ec.clear();
		CHECK(bufferedCopyWithProgress(src, dst, &bytes, ec) && bytes == 9 && readFile(dst) == "recovered");
	}

	/** @brief Own the FIFO and child process used by the killed-copy fixture. */
	struct Child {
		int fd = -1;
		int pid = -1;
		/** @brief Release the FIFO and reap the child even on assertion failure. */
		~Child() {
			if (pid > 0) {
				posix::kill(pid, posix::kSIGKILL);
				while (posix::waitpid(pid, nullptr, 0) < 0 && posix::error() == posix::kEINTR) {}
			}
			if (fd >= 0) {
				posix::close(fd);
			}
		}
	};

	/** @brief Start a child that copies from the FIFO until killed or EOF. */
	static void startKilledCopy(Child& child, const fs::path& fifo, const fs::path& dst) {
		child.fd = posix::open(fifo.c_str(), posix::kO_RDWR | posix::kO_NONBLOCK | posix::kO_CLOEXEC);
		CHECK(child.fd >= 0);
		child.pid = posix::fork();
		CHECK(child.pid >= 0);
		if (child.pid == 0) {
			posix::close(child.fd);
			GlobalState::g_operationCancelled = false;
			std::error_code ec;
			posix::_exit(bufferedCopyWithProgress(fifo, dst, nullptr, ec) ? 0 : 1);
		}
	}

	/** @brief Feed one complete chunk before the deadline. */
	static void feedKilledCopy(int fd, const std::string& chunk, std::chrono::steady_clock::time_point deadline) {
		std::size_t sent = 0;
		while (sent < chunk.size() && std::chrono::steady_clock::now() < deadline) {
			const auto n = posix::write(fd, chunk.data()+sent, chunk.size()-sent);
			if (n > 0) {
				sent += static_cast<std::size_t>(n);
			} else if (n < 0 && (posix::error() == posix::kEAGAIN || posix::error() == posix::kEINTR)) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} else {
				break;
			}
		}
		CHECK(sent == chunk.size());
	}

	/** @brief Wait for the partial to contain the entire supplied chunk. */
	static fs::path waitForCopyPartial(const fs::path& directory, std::size_t size,
		std::chrono::steady_clock::time_point deadline) {
		fs::path abandoned;
		while (std::chrono::steady_clock::now() < deadline) {
			const auto partials = copyPartials(directory);
			if (partials.size() == 1 && fs::file_size(partials.front()) == size) {
				abandoned = partials.front(); break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return abandoned;
	}

	/** @brief Kill and reap the copy process, returning its wait status. */
	static int killCopyChild(Child& child) {
		CHECK(posix::kill(child.pid, posix::kSIGKILL) == 0);
		int status = 0, waited;
		do { waited = posix::waitpid(child.pid, &status, 0); }
		while (waited < 0 && posix::error() == posix::kEINTR);
		CHECK(waited == child.pid);
		child.pid = -1;
		return status;
	}

	/** @brief Check whether the fixture filesystem can store and lock recovery markers. */
	static bool supportsCopyRecovery(const fs::path& path) {
		ReadFd file(path);
		if (posix::flock(file.fd, posix::kLOCK_EX | posix::kLOCK_NB) != 0) {
			return false;
		}
		if (posix::fsetxattr(file.fd, "user.isocmd.probe", "1", 1, 0) != 0) {
			return false;
		}
		CHECK(posix::fremovexattr(file.fd, "user.isocmd.probe") == 0);
		return true;
	}

	/** @brief Scan while locked and confirm that the same batch skips a second scan after SIGKILL. */
	static void checkBatchRecovery(Child& child, const fs::path& src, const fs::path& abandoned) {
		CopyRecovery batch;
		std::error_code ec;
		const auto dir = src.parent_path();
		CHECK(bufferedCopyWithProgress(src, dir/"first.iso", nullptr, ec, &batch));
		CHECK(fs::exists(abandoned));
		const int status = killCopyChild(child);
		CHECK(!posix::exited(status) && fs::file_size(abandoned) == 4*1024*1024);
		CHECK(bufferedCopyWithProgress(src, dir/"."/"second.iso", nullptr, ec, &batch));
		CHECK(batch.directories.size() == 1 && fs::exists(abandoned));
		ReadFd finished(dir/"second.iso");
		CHECK(posix::fgetxattr(finished.fd, "user.isocmd.copy-v3", nullptr, 0) < 0);
	}

	/** @brief Kill a real FIFO-fed copy and recover its abandoned output. */
	void killedCopyRecovery() {
		TempDir tmp;
		const auto fifo = tmp.path/"stream", dst = tmp.path/"destination.iso";
		const auto legacy = tmp.path/"destination.iso.part", src = tmp.path/"source.iso";
		writeFile(dst, "sentinel"); writeFile(legacy, "unrelated"); writeFile(src, "recovered");
		CHECK(posix::mkfifo(fifo.c_str(), 0600) == 0);
		Child child;
		startKilledCopy(child, fifo, dst);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		const std::string chunk(4*1024*1024, 'x');
		feedKilledCopy(child.fd, chunk, deadline);
		const auto abandoned = waitForCopyPartial(tmp.path, chunk.size(), deadline);
		CHECK(!abandoned.empty() && readFile(dst) == "sentinel");
		checkBatchRecovery(child, src, abandoned);
		CHECK(readFile(dst) == "sentinel" && readFile(legacy) == "unrelated");
		std::error_code ec;
		CHECK(bufferedCopyWithProgress(src, dst, nullptr, ec));
		CHECK(readFile(dst) == "recovered" && readFile(src) == "recovered");
		CHECK(readFile(legacy) == "unrelated");
		if (supportsCopyRecovery(src)) {
			CHECK(copyPartials(tmp.path).empty());
		} else {
			CHECK(fs::file_size(abandoned) == chunk.size());
		}
	}
} // namespace isocmd_tests
