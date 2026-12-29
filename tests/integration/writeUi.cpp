// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file writeUi.cpp
 * @brief Exercises USB mapping, progress rendering and asynchronous cancellation with injected writers.
 */

#include "../common/testHarness.h"

import isocmd.frontend.util.editor.lineEditor;
import isocmd.backend.infra.cancellation;
import isocmd.backend.threadpool.threadpool;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.util.editor.bindings.hotkeys;
import isocmd.backend.config.settings;
import isocmd.frontend.util.display.themes;
import isocmd.frontend.util.prompts.pause;
import isocmd.frontend.tui.write2usb.mapping;
import isocmd.backend.write2usb.device.pairValidation;
import isocmd.frontend.util.write2usb.dispatch;
import isocmd.frontend.util.write2usb.screen;
import isocmd.backend.write2usb.state.task;
import isocmd.backend.write2usb.support.checksum;
import isocmd.backend.write2usb.state.draining;

namespace isocmd_tests {
	namespace {
		using Pairs = std::vector<std::pair<IsoInfo, std::string>>;
		using namespace std::chrono_literals;

		/**
		 * @brief Supply deterministic device names without enumerating hardware.
		 */
		std::vector<std::string> fakeDevices() {
			return {"/dev/null", "/dev/zero", "/dev/full"};
		}

		/**
		 * @brief Resolve test mappings against the fixture device list.
		 */
		Pairs fakeValidate(const std::vector<std::pair<std::size_t, std::string>>& map,
			const std::vector<IsoInfo>& isos, bool denied, std::vector<UsbValidationRecord>& errors) {
			Pairs result;
			const auto devices = fakeDevices();
			for (const auto& [index, device] : map) {
				if (denied || index<1 || index>isos.size() || std::find(devices.begin(), devices.end(), device) == devices.end()) {
					errors.push_back({UsbValidationError::MappingsChanged, {}, {}, {}, 0, 0}); continue;
				}
				result.emplace_back(isos[index-1], device);
			}
			return result;
		}

		/**
		 * Release a simulated drain at validation, after the mapping list was drawn.
		 */
		Pairs validateAfterDrain(const std::vector<std::pair<std::size_t, std::string>>& map,
			const std::vector<IsoInfo>& isos, bool denied, std::vector<UsbValidationRecord>& errors) {
			g_drainingManager.releaseDevice("/dev/zero");
			return fakeValidate(map, isos, denied, errors);
		}

		std::mutex recordMutex;
		std::vector<std::tuple<std::size_t, std::string, std::string>> calls;
		std::atomic<int> mode{0};
		std::atomic<bool> expectVerification{false};

		/**
		 * @brief Record the row association and simulate write and verification progress.
		 */
		bool fakeWriter(const std::string& source, const std::string& device, std::size_t index, std::vector<ProgressInfo>& progress) {
			// Never open a device. A wrong row association is recorded as a failed call.
			{
				std::lock_guard lock(recordMutex);
				calls.emplace_back(index, source, device);
			}
			auto& row = progress.at(index);
			if (row.sourcePath != source || row.device != device || row.verifyRequested != expectVerification.load()) {
				return false;
			}
			row.progress = 50; row.speed = 12.3; row.bytesWritten = 100;
			// The slowest device has distinct write and verification phases.
			std::this_thread::sleep_for(device == "/dev/zero" ? 200ms : 10ms);
			if (mode == 2) { row.progress = 40; row.bytesWritten = 80; return false; }
			row.progress = 100; row.speed = 20.0; row.bytesWritten = 200;
			row.writeCompleted = true;
			if (mode == 4) {
				// Expose the publication boundary to the live renderer.
				row.verificationUnavailable.store(true);
				std::this_thread::sleep_for(400ms);
				usb_verify::checkVerificationSupport(row, false);
				return row.completed.load();
			}
			if (row.verifyRequested) {
				row.verificationSpeed = 100.0; row.verifying = true; row.progress = 0;
				std::this_thread::sleep_for(device == "/dev/zero" ? 400ms : 10ms);
				row.progress = 100; row.bytesVerified = 200;
			}
			if (mode == 1 && device == "/dev/zero") {
				return false;
			}
			return true;
		}

		/**
		 * @brief Verify argument order, verification flags and aggregate status without opening a
		 * device.
		 */
		void checkSilentBatch(const Pairs& pairs) {
			// Argument order differs from display order. No real device is opened.
			for (bool verify : {false, true}) {
				mode = verify ? 1 : 0;
				expectVerification = verify;
				calls.clear();
				const bool ok = WriteExecution::performSilent(pairs, fakeWriter, verify);
				restoreInput();
				CHECK(ok == !verify);
				std::sort(calls.begin(), calls.end());
				CHECK(calls.size() == pairs.size());
				for (std::size_t i = 0; i < pairs.size(); ++i) {
					const auto& [index, path, device] = calls[i];
					CHECK(index == i && path == pairs[i].first.path && device == pairs[i].second);
				}
			}
		}

		std::binary_semaphore resumeCancelledWriter{0};
		std::atomic<bool> cancelledAfterReset{false}, bufferedSnapshot{false};

		/**
		 * @brief Hold a cancelled writer past the UI return to exercise asynchronous cleanup.
		 */
		bool blockedWriter(const std::string&, const std::string&, std::size_t index,
			std::vector<ProgressInfo>& progress) {
			auto& row = progress.at(index);
			std::raise(posix::kSIGINT);
			resumeCancelledWriter.acquire();
			cancelledAfterReset = observeUsbWriteCancellation(row.cancelToken, &row.cancelObserved);
			bufferedSnapshot = row.bufferedWrites == true;
			return false;
		}

		/**
		 * @brief Simulate a subsequent writer after global cancellation has been cleared.
		 */
		bool freshWriter(const std::string&, const std::string&, std::size_t index,
			std::vector<ProgressInfo>& progress) {
			const auto& row = progress.at(index);
			return !isUsbWriteCancelled(row.cancelToken) && row.bufferedWrites == false;
		}

		/**
		 * @brief Verify that a cancelled writer drains independently of the next batch.
		 */
		void checkAsyncCancellation(const Pairs& mappings) {
			setupSignalHandlerCancellations();
			GlobalState::g_operationCancelled = false;
			ConfigCache::set("buffered_writes", "on");
			bool succeeded = true;
			const Pairs single{mappings.front()};
			auto screen = WriteExecution::performWithWriter(single, blockedWriter, &succeeded, false);
			const bool reserved = g_drainingManager.isDeviceDraining(single.front().second);
			stopWriteScreen(*screen);
			GlobalState::g_operationCancelled = false;
			ConfigCache::set("buffered_writes", "off");
			// Another device can finish before the old writer is released.
			setupSignalHandlerCancellations();
			bool nextSucceeded = false;
			const Pairs next{mappings.at(1)};
			auto nextScreen = WriteExecution::performWithWriter(next, freshWriter, &nextSucceeded, false);
			stopWriteScreen(*nextScreen);
			const bool stillReserved = g_drainingManager.isDeviceDraining(single.front().second);
			resumeCancelledWriter.release();
			g_drainingManager.joinAll();
			CHECK(!succeeded && reserved && stillReserved && nextSucceeded);
			CHECK(cancelledAfterReset && bufferedSnapshot);
			CHECK(!g_drainingManager.isDeviceDraining(single.front().second));
			CHECK(!g_drainingCancelled.load());
			std::cout << "TEST-ASYNC-CANCELLATION-PASS\n" << std::flush;
		}

		/**
		 * @brief Wait for the test driver to acknowledge the current display.
		 */
		void waitInput() {
			CHECK(std::cin.get() == '\n');
		}

		/**
		 * A blocking std::cin.get() can defer SIGWINCH under TSan (libc's internal
		 * read is not necessarily intercepted). Keep this fixture at intercepted
		 * syscall boundaries so the real signal handler/relay can repaint while
		 * waiting for the parent. Never request a repaint directly from the test.
		 */
		/**
		 * @brief Wait for the driver's next progress-screen command.
		 */
		void waitProgressInput() {
			const auto deadline = std::chrono::steady_clock::now() + 90s;
			while (std::chrono::steady_clock::now() < deadline) {
				posix::pollfd pfd{posix::kSTDIN_FILENO, posix::kPOLLIN, 0};
				const int ready = posix::poll(&pfd, 1, 50);
				if (ready < 0 && posix::error() == posix::kEINTR) {
					continue;
				}
				CHECK(ready >= 0);
				if (ready == 0) {
					continue;
				}
				CHECK(!(pfd.revents & posix::kPOLLNVAL));
				if (pfd.revents & (posix::kPOLLIN | posix::kPOLLHUP | posix::kPOLLERR)) {
					char input{};
					const auto count = posix::read(posix::kSTDIN_FILENO, &input, 1);
					if (count < 0 && posix::error() == posix::kEINTR) {
						continue;
					}
					CHECK(count == 1 && input == '\n');
					return;
				}
			}
			throw std::runtime_error("timed out waiting for progress fixture input");
		}

		/**
		 * @brief Exercise hotplug and busy-state changes during device selection.
		 */
		void checkLiveDevices(const std::vector<IsoInfo>& isos) {
			// Simulate hotplug and drain transitions on successive idle probes.
			auto changingDevices = [] {
				static unsigned probes = 0;
				++probes;
				if (probes == 4) {
					g_drainingManager.reserveDevice("/dev/zero");
				}
				if (probes == 7) {
					g_drainingManager.releaseDevice("/dev/zero");
				}
				if (probes >= 10) {
					return std::vector<std::string>{"/dev/null"};
				}
				if (probes == 5 || probes == 8) {
					// Enumeration order alone must not replace the displayed snapshot.
					return std::vector<std::string>{"/dev/zero", "/dev/null"};
				}
				if (probes >= 4) {
					return std::vector<std::string>{"/dev/null", "/dev/zero"};
				}
				return std::vector<std::string>{};
			};
			CHECK(WriteMapping::collectWithDevices(isos, changingDevices, fakeValidate, false).empty());
			CHECK(!g_drainingManager.isDeviceDraining("/dev/zero"));
			std::cout << "TEST-LIVE-DEVICES-DONE\n" << std::flush;
		}

		/** @brief Three targets for one image must be reduced to the two-worker limit. */
		void checkMappedJobLimit(const IsoInfo& iso) {
			auto& pool = getStaticThreadPool();
			pool.resize(2);
			const auto pairs = WriteMapping::collectWithDevices({iso}, fakeDevices, fakeValidate, false);
			CHECK(pairs.size() == 2);
			CHECK(pairs[0].second == "/dev/zero" && pairs[1].second == "/dev/null");
			// The following three-target fixture must also work on two-core hosts.
			pool.resize(3);
			std::cout << "TEST-JOB-LIMIT-DONE\n" << std::flush;
		}

		/** @brief Replace one selected target between initial validation and confirmation. */
		void checkChangedTarget(const std::vector<IsoInfo>& isos) {
			static bool replaced = false;
			replaced = false;
			auto devices = [] {
				return std::vector<std::string>{"/dev/null", replaced ? "/dev/full" : "/dev/zero"};
			};
			auto validate = [](const std::vector<std::pair<std::size_t, std::string>>& map,
				const std::vector<IsoInfo>& images, bool denied, std::vector<UsbValidationRecord>& errors) {
				CHECK(!replaced);
				auto pairs = fakeValidate(map, images, denied, errors);
				CHECK(pairs.size() == 2);
				replaced = true;
				return pairs;
			};
			CHECK(WriteMapping::collectWithDevices(isos, devices, validate, false).empty());
			CHECK(replaced);
			std::cout << "TEST-CHANGED-TARGET-DONE\n" << std::flush;
		}
	} // namespace

	/**
	 * @brief Exercises mapping and write progress using injected device and writer functions.
	 */
	int writeUiChild() {
		try {
			setupLineEditorToIgnoreCtrlC(); editorBindKeySequence("\033", exit_handler);
			updateSkinColor(); UI::Palette::updateDefaultColors();
			const std::vector<IsoInfo> isos{makeIsoInfo("/fixture/iso10.iso", "/fixture/iso10.iso", 100),
				makeIsoInfo("/fixture/selected/images/collection/playstation/samples/iso2.iso",
					"/fixture/selected/images/collection/playstation/samples/iso2.iso", 200)};
			auto twoDevices = [] { return std::vector<std::string>{"/dev/zero", "/dev/null"}; };
			auto cancelled = WriteMapping::collectWithDevices(isos, twoDevices, fakeValidate, false);
			CHECK(cancelled.empty());
			std::cout<<"TEST-MAPPING-CANCELLED\n"<<std::flush;
			checkLiveDevices(isos);
			checkChangedTarget(isos);
			checkMappedJobLimit(isos.front());
			ConfigCache::set("checksum_verification", "on");
			g_drainingManager.reserveDevice("/dev/zero");
			auto mappings = WriteMapping::collectWithDevices(isos, fakeDevices, validateAfterDrain, false);
			CHECK(!g_drainingManager.isDeviceDraining("/dev/zero"));
			CHECK(write2usbChecksumEnabled());
			CHECK(mappings.size() == 3);
			CHECK(mappings[0].first.filename == "iso2.iso" && mappings[0].second == "/dev/zero");
			CHECK(mappings[1].first.filename == "iso10.iso" && mappings[1].second == "/dev/null");
			CHECK(mappings[2].first.filename == "iso2.iso" && mappings[2].second == "/dev/full");
			const std::vector<std::tuple<std::size_t, std::string, std::string>> expected{
				{0, "/fixture/selected/images/collection/playstation/samples/iso2.iso", "/dev/full"}, {1, "/fixture/selected/images/collection/playstation/samples/iso2.iso", "/dev/zero"}, {2, "/fixture/iso10.iso", "/dev/null"}};
			for (int result = 0;result<5;++result) {
				mode = result == 3?0:result; calls.clear();
				setupSignalHandlerCancellations(); GlobalState::g_operationCancelled = false;
				const bool expectedSuccess = result == 0 || result == 3 || result == 4;
				bool allSucceeded = !expectedSuccess; // Start with the opposite expected result.
				ConfigCache::set("checksum_verification", result == 3 ? "off" : "on");
				expectVerification = result != 3;
				auto screen = WriteExecution::performWithWriter(mappings, fakeWriter, &allSucceeded, write2usbChecksumEnabled());
				CHECK(allSucceeded == expectedSuccess);
				std::sort(calls.begin(), calls.end()); CHECK(calls == expected);
				stopWriteScreen(*screen);
				std::cout<<"TEST-WRITE-RESULT-"<<result<<'\n'<<std::flush;
				waitInput();
			}
			ConfigCache::set("checksum_verification", "off");
			checkSilentBatch(mappings);
			checkAsyncCancellation(mappings);
			std::cout<<"TEST-VERIFY-OFF\n"<<std::flush;
			auto skipped = WriteMapping::collectWithDevices(isos, fakeDevices, fakeValidate, false);
			CHECK(skipped.size() == 2 && !write2usbChecksumEnabled());
			CHECK(skipped[0].first.filename == "iso2.iso" && skipped[0].second == "/dev/zero");
			CHECK(skipped[1].first.filename == "iso10.iso" && skipped[1].second == "/dev/null");
			std::cout<<"TEST-WRITE-UI-PASS\n"<<std::flush;
			return 0;
		} catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
	}

	/**
	 * @brief Verify that a late signal leaves completed and failed device outcomes intact.
	 */
	static void checkLateWriteSignals(const std::shared_ptr<std::vector<ProgressInfo>>& rows,
		const std::shared_ptr<WriteSync>& sync) {
		// A late signal must not turn a finished failure or a success into CXL.
		for (bool success : {false, true}) {
			(*rows)[1].progress = success ? 100 : 60;
			(*rows)[1].readbackComplete = success;
			(*rows)[1].failed = !success;
			(*rows)[1].completed = success;
			sync->finishedTasks = rows->size();
			sync->completedTasks = success ? 3 : 2;
			GlobalState::g_operationCancelled = true;
			auto lateScreen = createWriteScreen(rows, sync, getWriteTheme());
			startWriteScreen(*lateScreen);
			CHECK(finishWriteScreen(*lateScreen, 1s) == success);
			waitProgressInput();
			stopWriteScreen(*lateScreen);
		}

		// Freeze after N/A is published but before complete() stores its flag.
		auto& pending = (*rows)[1];
		pending.completed = false;
		pending.verifying = false;
		pending.readbackComplete = false;
		pending.verificationUnavailable = true;
		sync->finishedTasks = 2;
		sync->completedTasks = 2;
		GlobalState::g_operationCancelled = true;
		auto unavailable = createWriteScreen(rows, sync, getWriteTheme());
		startWriteScreen(*unavailable);
		CHECK(finishWriteScreen(*unavailable, 1s));
		waitProgressInput();
		stopWriteScreen(*unavailable);
	}

	/**
	 * @brief Exercises progress and result rendering with simulated write and verification states.
	 */
	int progressScreenChild() {
		try {
			updateSkinColor(); UI::Palette::updateDefaultColors();
			auto rows = std::make_shared<std::vector<ProgressInfo>>();
			rows->emplace_back("very-long-fixture-image-for-resize-testing.iso", "/dev/null", "1 MiB", "fixture1");
			rows->emplace_back("second-fixture.iso", "/dev/zero", "1 MiB", "fixture2");
			rows->emplace_back("third-fixture.iso", "/dev/full", "1 MiB", "fixture3");
			(*rows)[0].progress = 10; (*rows)[0].speed = 0.05;
			(*rows)[1].progress = 50; (*rows)[1].speed = 20.0; (*rows)[1].verificationSpeed = 12.3;
			for (auto& row : *rows) {
				row.verifyRequested = true;
			}
			(*rows)[1].writeCompleted = true; (*rows)[1].verifying = true;
			(*rows)[2].progress = 99; (*rows)[2].speed = 2048.0;
			auto sync = std::make_shared<WriteSync>();
			setupSignalHandlerCancellations(); GlobalState::g_operationCancelled = false;
			auto screen = createWriteScreen(rows, sync, getWriteTheme());
			startWriteScreen(*screen);
			const auto batchStart = std::chrono::steady_clock::now();
			waitProgressInput();
			// Exercise single-digit and 100% progress before the final result.
			(*rows)[0].progress = 5;
			(*rows)[1].verificationSpeed = 12800.0; (*rows)[1].progress = 100;
			waitProgressInput();
			(*rows)[0].progress = 100; (*rows)[0].writeCompleted = true;
			(*rows)[0].verificationSpeed = 100.0; (*rows)[0].verifying = true; (*rows)[0].completed = true;
			(*rows)[1].progress = 99; (*rows)[1].readbackComplete = true;
			(*rows)[1].failed = true;
			// Third device finished writing, but its readback was cancelled.
			(*rows)[2].progress = 60; (*rows)[2].verificationSpeed = 40; (*rows)[2].writeCompleted = true; (*rows)[2].verifying = true;
			sync->completedTasks = 1; sync->finishedTasks = 2;
			GlobalState::g_operationCancelled = true;
			CHECK(!finishWriteScreen(*screen, std::chrono::steady_clock::now()-batchStart));
			// Simulate a draining worker finishing after the result was published.
			(*rows)[2].completed = true; (*rows)[2].progress = 100;
			waitProgressInput();
			// Transfer resize ownership to the real pause prompt, as the UI does.
			setWriteScreenPrompt(*screen, "↵ to continue...");
			pressEnterToContinueWithRepaint([&] { repaintWriteScreen(*screen); });
			stopWriteScreen(*screen); stopWriteScreen(*screen);
			checkLateWriteSignals(rows, sync);
			GlobalState::g_operationCancelled = false;
			std::cout<<"TEST-PROGRESS-PASS\n"<<std::flush;
			return 0;
		} catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
	}
} // namespace isocmd_tests
