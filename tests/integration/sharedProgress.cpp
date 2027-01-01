// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file sharedProgress.cpp
 * @brief Provides deterministic shared progress-bar cancellation fixtures.
 */

#include "../common/testHarness.h"

import isocmd.backend.infra.cancellation;
import isocmd.backend.app.mode;
import isocmd.frontend.util.editor.lineEditor;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.util.output.bar.progress;
import isocmd.frontend.util.display.themes;

namespace isocmd_tests {
	namespace {
		/**
		 * @brief Simulate a background editor event during progress reporting.
		 */
		int backgroundHook() { return 0; }
		int verbosePromptChecks = 0;

		/**
		 * @brief Runs inside the native editor after the verbose prompt hooks are installed.
		 */
		int checkVerboseResizeSetup() {
			CHECK(editorResizeHook && editorResizeWakeFd >= 0);
			CHECK(!editorEventHook && !editorCatchSigwinch && editorResizeSafetyCheck);
			++verbosePromptChecks;
			return 0;
		}

		/**
		 * @brief Changes worker counters after SIGINT, while the bar is still running.
		 */
		void interruptedProgress(bool trackBytes, bool fullBytes = false) {
			GlobalState::g_operationCancelled = false;
			setupSignalHandlerCancellations();
			std::atomic<std::size_t> completed{3}, failed{2}, skipped{1}, bytes{fullBytes ? 1000u : 200u}, cancelled{0};
			std::atomic<bool> done{false};
			bool verbose = true;
			std::jthread worker([&](std::stop_token stop) {
				while (!stop.stop_requested() && !GlobalState::g_operationCancelled.load()) {
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				if (stop.stop_requested()) {
					return;
				}
				completed = 4;
				failed = 4;
				cancelled = 2;
				skipped = 2;
				bytes = fullBytes ? 1000u : 900u;
				// Allow several redraws before cleanup finishes.
				std::this_thread::sleep_for(std::chrono::milliseconds(300));
				done.store(true, std::memory_order_release);
			});
			const std::string operation = trackBytes ? "c2iso" : "mount";
			const std::string header = "\nProcessing " + operation + "\n";
			std::cout << header << std::flush;
			displayProgressBarWithSize(ProgressBarContext{
				.completedBytes = trackBytes ? &bytes : nullptr,
				.totalBytes = trackBytes ? std::size_t{1000} : std::size_t{0},
				.completedTasks = &completed,
				.failedTasks = &failed,
				.totalTasks = 10,
				.isComplete = &done,
				.verbose = &verbose,
				.operation = operation,
				.header = header,
				.skippedTasks = &skipped,
				.cancelledTasks = &cancelled});
			worker.join();
			CHECK(!verbose && GlobalState::g_operationCancelled);
			CHECK(completed == 4 && failed == 4 && skipped == 2 && bytes == (fullBytes ? 1000u : 900u));
		}

		/**
		 * @brief Exercises completion before the first live frame, with and without cancellation.
		 */
		void immediateProgress(bool cancelled) {
			GlobalState::g_operationCancelled = cancelled;
			setupSignalHandlerCancellations();
			std::atomic<std::size_t> completed{cancelled ? 2u : 10u}, failed{cancelled ? 8u : 0u}, cancelledTasks{cancelled ? 8u : 0u};
			std::atomic<bool> done{true};
			bool verbose = true;
			const std::string header = "\nProcessing umount\n";
			std::cout << header << std::flush;
			displayProgressBarWithSize(ProgressBarContext{
				.completedBytes = nullptr,
				.totalBytes = 0,
				.completedTasks = &completed,
				.failedTasks = &failed,
				.totalTasks = 10,
				.isComplete = &done,
				.verbose = &verbose,
				.operation = "umount",
				.header = header,
				.skippedTasks = nullptr,
				.cancelledTasks = &cancelledTasks});
			CHECK(!verbose);
		}

		/**
		 * @brief A late SIGINT must not turn real outcomes into cancellations.
		 */
		void lateSignalProgress(std::size_t successes, std::size_t failures, std::size_t skips, std::size_t transferred = 10) {
			GlobalState::g_operationCancelled = true;
			setupSignalHandlerCancellations();
			std::atomic<std::size_t> completed{successes}, failed{failures}, skipped{skips}, cancelled{0}, bytes{transferred};
			std::atomic<bool> done{true};
			bool verbose = true;
			const std::string header = "\nProcessing mount\n";
			std::cout << header << std::flush;
			displayProgressBarWithSize(ProgressBarContext{
				.completedBytes = &bytes,
				.totalBytes = 10,
				.completedTasks = &completed,
				.failedTasks = &failed,
				.totalTasks = 10,
				.isComplete = &done,
				.verbose = &verbose,
				.operation = "mount",
				.header = header,
				.skippedTasks = &skipped,
				.cancelledTasks = &cancelled});
			CHECK(!verbose);
		}

		/**
		 * @brief A no-op conversion must reach 100% without claiming successful work or bytes.
		 */
		void skippedProgress() {
			GlobalState::g_operationCancelled = false;
			setupSignalHandlerCancellations();
			std::atomic<std::size_t> completed{0}, failed{0}, skipped{10}, bytes{0};
			std::atomic<bool> done{true};
			bool verbose = true;
			const std::string header = "\nProcessing c2iso\n";
			std::cout << header << std::flush;
			displayProgressBarWithSize(ProgressBarContext{
				.completedBytes = &bytes,
				.totalBytes = 1000,
				.completedTasks = &completed,
				.failedTasks = &failed,
				.totalTasks = 10,
				.isComplete = &done,
				.verbose = &verbose,
				.operation = "c2iso",
				.header = header,
				.skippedTasks = &skipped});
			CHECK(!verbose);
		}

		/**
		 * @brief Suppress SIGWINCH so the final report must detect dimension changes itself.
		 */
		void skippedProgressWithoutResizeSignals() {
			posix::sigset_t mask{}, previous{};
			posix::sigemptyset(&mask);
			posix::sigaddset(&mask, posix::kSIGWINCH);
			CHECK(posix::sigprocmask(posix::kSIG_BLOCK, &mask, &previous) == 0);
			skippedProgress();
			CHECK(posix::sigprocmask(posix::kSIG_SETMASK, &previous, nullptr) == 0);
		}

		/** @brief Exercise a large zero-byte batch with stdin redirected to EOF. */
		void redirectedProgress() {
			ReadFd nullInput("/dev/null");
			struct RestoreInput {
				int fd = posix::dup(posix::kSTDIN_FILENO);
				~RestoreInput() {
					if (fd >= 0) {
						posix::dup2(fd, posix::kSTDIN_FILENO);
						posix::close(fd);
					}
					GlobalState::isNonInteractive = false;
				}
			} restore;
			CHECK(restore.fd >= 0);
			CHECK(posix::dup2(nullInput.fd, posix::kSTDIN_FILENO) == posix::kSTDIN_FILENO);
			GlobalState::isNonInteractive = true;
			std::atomic<std::size_t> completed{1}, failed{0}, bytes{0};
			std::atomic<bool> done{false};
			bool verbose = false;
			std::jthread worker([&] {
				std::this_thread::sleep_for(std::chrono::milliseconds(400));
				completed = 713400;
				done.store(true, std::memory_order_release);
			});
			displayProgressBarWithSize(ProgressBarContext{
				.completedBytes = &bytes, .totalBytes = 0,
				.completedTasks = &completed, .failedTasks = &failed, .totalTasks = 713400,
				.isComplete = &done, .verbose = &verbose, .operation = "rm",
				.header = "\nProcessing redirected input\n"});
			worker.join();
			CHECK(verbose);
		}
	} // namespace

	/**
	 * @brief Run the child process for batch progress and final reports.
	 */
	int sharedProgressChild() {
		try {
			updateSkinColor(); UI::Palette::updateDefaultColors();
			editorClearHistory();
			editorAddHistory("older history entry");
			editorAddHistory("recent history entry");
			editorEventHook = backgroundHook;
			editorStartupHook = checkVerboseResizeSetup;
			const int savedCatch = editorCatchSigwinch;
			const bool savedSafetyCheck = editorResizeSafetyCheck;
			interruptedProgress(false);
			interruptedProgress(true);
			interruptedProgress(true, true);
			immediateProgress(true);
			immediateProgress(false);
			lateSignalProgress(10, 0, 0);
			lateSignalProgress(4, 3, 3);
			lateSignalProgress(0, 10, 0, 0);
			lateSignalProgress(4, 6, 0, 4);
			lateSignalProgress(0, 0, 10);
			skippedProgressWithoutResizeSignals();
			CHECK(verbosePromptChecks == 11);
			CHECK(editorEventHook == backgroundHook && editorCatchSigwinch == savedCatch);
			CHECK(!editorResizeHook && editorResizeWakeFd == -1);
			CHECK(editorResizeSafetyCheck == savedSafetyCheck);
			editorStartupHook = nullptr;
			editorEventHook = nullptr;
			CHECK(editorHistoryList() == std::vector<std::string>{"older history entry", "recent history entry"});
			CHECK(editorKeySequenceHandler("\033[A") == editorPreviousHistory);
			CHECK(editorKeySequenceHandler("\033[B") == editorNextHistory);
			CHECK(editorKeySequenceHandler("\033[5~") == editorPreviousHistory);
			CHECK(editorKeySequenceHandler("\033[6~") == editorNextHistory);
			editorClearHistory();
			GlobalState::g_operationCancelled = false;
			redirectedProgress();
			std::cout << "TEST-SHARED-PROGRESS-PASS\n" << std::flush;
			return 0;
		} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
	}
} // namespace isocmd_tests
