// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file usbWriter.cpp
 * @brief Tests USB writer validation and Windows copy behavior using regular files.
 */

#include "../common/threadFaults.h"
#include "../common/ioFaults.h"

import isocmd.platform.joiningThread;

import isocmd.infra.cancellation;
import isocmd.write2usb.writer.writer;
import isocmd.write2usb.state.writeState;
import isocmd.write2usb.windows.windowsWriter;
import isocmd.write2usb.windows.windowsWriterEngine;
import isocmd.write2usb.writer.checksum;

namespace {
	thread_local unsigned failEntryAllocation = 0;
}

// Fail the selected checked array allocation on the requesting test thread.
void* operator new[](std::size_t bytes, const std::nothrow_t&) noexcept {
	if (failEntryAllocation && --failEntryAllocation == 0) return nullptr;
	return ::operator new[](bytes);
}

namespace isocmd_tests {

	void windowsEntryAllocation() {
		write2usb_detail::IsoEntryList entries;
		write2usb_detail::IsoCopyEntry first{{}, {}, 0, true};
		failEntryAllocation = 1;
		CHECK(!entries.append(std::move(first)));
		CHECK(entries.view().empty());

		// Fill the first block, fail its expansion, then retry with the same list.
		for (unsigned i = 0; i < 16; ++i)
			CHECK(entries.append({"source", "target", i, false}));
		write2usb_detail::IsoCopyEntry next{"next", "dest", 16, true};
		failEntryAllocation = 1;
		CHECK(!entries.append(std::move(next)));
		CHECK(entries.view().size() == 16);
		CHECK(entries.append({"next", "dest", 16, true}));
		CHECK(entries.view().size() == 17 && entries.view().back().isDir);
		for (unsigned i = 0; i < 16; ++i) {
			const auto& entry = entries.view()[i];
			CHECK(std::string_view(entry.src.get()) == "source" &&
				std::string_view(entry.dst.get()) == "target" && entry.size == i && !entry.isDir);
		}
		// Fail checksum storage, directory views and directory scratch independently.
		using namespace windowsWriter_engine::copy;
		TempDir tmp;
		const auto destination = tmp.path / "nested" / "directory";
		const std::array manifest{write2usb_detail::IsoCopyEntry{tmp.path, destination, 0, true}};
		CopyChecksums checksums;
		std::atomic<std::uint64_t> total{0};
		for (unsigned allocation : {1u, 2u, 3u}) {
			failEntryAllocation = allocation;
			CHECK(!processEntries(manifest, write2usb_detail::IsoType::FatOnly, "", 0, nullptr,
				total, CopyOptions{.checksums = &checksums}));
			CHECK(!failEntryAllocation && checksums.empty() && total == 0);
			CHECK(!fs::exists(destination));
		}
		CHECK(processEntries(manifest, write2usb_detail::IsoType::FatOnly, "", 0, nullptr,
			total, CopyOptions{.checksums = &checksums}));
		CHECK(fs::is_directory(destination) && checksums.empty());

	}


	void windowsEntryPaths() {
		using namespace write2usb_detail;
		TempDir tmp;
		const auto root = tmp.path / "image";
		fs::create_directories(root / "Sources");
		writeFile(root / "Sources/BOOT.WIM", "boot");
		writeFile(root / "Sources/install.wim", "payload");
		fs::create_directory_symlink(root, root / "loop");
		IsoEntryList payload, esp;
		std::uint64_t total = 0;
		auto scan = [&](bool (*cancelled)()) {
			return enumerateIsoEntries(root.native(), IsoType::WindowsInstall, "/fat", "/ntfs",
				payload, esp, total, cancelled);
		};
		CHECK(!scan([] { return true; }));
		for (unsigned allocation : {1u, 2u}) {
			failEntryAllocation = allocation;
			CHECK(!scan([] { return false; }));
			CHECK(!failEntryAllocation && !total && esp.view().empty() && payload.view().empty());
		}
		CHECK(scan([] { return false; }));
		CHECK(total == 11 && esp.view().size() == 1 && payload.view().size() == 2);
		CHECK(payload.view()[0].isDir);
		CHECK(std::string_view(esp.view()[0].dst.get()) == "/fat/Sources/BOOT.WIM");
		CHECK(std::string_view(payload.view()[1].dst.get()) == "/ntfs/Sources/install.wim");
		CHECK(readFile(esp.view()[0].src.get()) == "boot");
		CHECK(readFile(payload.view()[1].src.get()) == "payload");
	}

	void joiningThreadLifecycle() {
		for (unsigned round = 0; round < 32; ++round) {
			ThreadFaultScope fault(1);
			int calls = 0;
			auto owner = std::make_shared<int>(42);
			{
				posix::JoiningThread thread;
				CHECK(thread.start([owner] {}) == posix::kEAGAIN);
				CHECK(owner.use_count() == 1);
				thread.join();
				CHECK(thread.start([&] { ++calls; }) == 0);
				CHECK(thread.start([] {}) == posix::kEBUSY);
				thread.join();
				thread.join();
				CHECK(calls == 1);
				CHECK(thread.start([&] { ++calls; }) == 0);
			} // destructor must join the restarted worker
			CHECK(calls == 2);
			CHECK(fault.attempts == 3 && fault.started == 2 && fault.joined == 2);
		}
	}

	void windowsMonitorLifecycle() {
		std::atomic<std::uint64_t> written{0};
		for (bool cancelled : {false, true}) {
			ProgressInfo row("test.iso", "test", "1 KiB", "test.iso");
			row.cancelObserved = cancelled;
			ThreadFaultScope fault(1);
			write2usb_detail::WindowsCopyMonitor monitor;
			CHECK(!monitor.start(row, written, 1024));
			CHECK(row.failed.load() == !cancelled);
			CHECK(!row.completed && !row.writeCompleted && row.bytesWritten == 0);
			CHECK(fault.attempts == 1 && !fault.started && !fault.joined);
		}
		ProgressInfo retry("test.iso", "test", "1 KiB", "test.iso");
		ThreadFaultScope threads;
		{
			write2usb_detail::WindowsCopyMonitor monitor;
			CHECK(monitor.start(retry, written, 1024));
			monitor.stop();
			CHECK(threads.joined == 1);
			CHECK(monitor.start(retry, written, 1024));
		}
		CHECK(threads.started == 2 && threads.joined == 2);
		CHECK(!retry.failed && !retry.completed && !retry.writeCompleted);
	}

	void windowsThreadLifecycle() {
		using write2usb_detail::IsoCopyEntry;
		using write2usb_detail::IsoType;
		using windowsWriter_engine::copy::processEntries;
		TempDir tmp;
		const auto src = tmp.path/"source", dst = tmp.path/"target";
		const std::string data(16385, 'x');
		writeFile(src, data);
		std::vector<char> buffer(4096);
		// A cancellation after a real write must drain the pending reader.
		struct ResetCancellation {
			~ResetCancellation() { GlobalState::g_operationCancelled = false; }
		} reset;
		for (unsigned round = 0; round < 8; ++round) {
			writeFile(dst, "sentinel");
			{
				ThreadFaultScope threads;
				io_faults::Plan plan;
				ReadFd target(dst);
				plan[io_faults::Call::Pwrite].set(io_faults::Identity(target.fd), {
					io_faults::cancelAfterShort(137, [] { GlobalState::g_operationCancelled = true; })});
				io_faults::Scope scope(plan);
				std::atomic<std::uint64_t> total{0};
				CHECK(!processEntries(std::array{IsoCopyEntry{src, dst, data.size(), false}}, IsoType::FatOnly,
					"", buffer.size(), buffer.data(), total,
					windowsWriter_engine::copy::CopyOptions{.buffered = true}));
				CHECK(plan[io_faults::Call::Pwrite].consumed());
				CHECK(threads.attempts == 1 && threads.started == 1 && threads.joined == 1);
				CHECK(fs::file_size(dst) == 0 && readFile(src) == data);
			}
			GlobalState::g_operationCancelled = false;
			for (unsigned failAt : {1u, 0u}) {
				ThreadFaultScope fault(failAt);
				std::atomic<std::uint64_t> total{0};
				windowsWriter_engine::copy::CopyChecksums checksums;
				const bool result = processEntries(std::array{IsoCopyEntry{src, dst, data.size(), false}},
					IsoType::FatOnly, "", buffer.size(), buffer.data(), total,
					windowsWriter_engine::copy::CopyOptions{.checksums = &checksums, .buffered = true});
				CHECK(result == (failAt == 0));
				CHECK(fault.attempts == 1 && fault.started == fault.joined);
				CHECK(fault.started == (failAt == 0 ? 1u : 0u));
				CHECK(readFile(src) == data);
				if (failAt) {
					CHECK(total == 0 && fs::file_size(dst) == 0 && checksums.empty());
				} else {
					usb_verify::Checksum64 expected;
					expected.update(data.data(), data.size());
					CHECK(total == data.size() && readFile(dst) == data);
					CHECK(std::ranges::equal(checksums.view(), std::array{expected.value}));
				}
			}
		}
	}

	/**
	 * @brief Exercise USB writer validation and Windows copy engine.
	 */
	void usbWriter() {

		TempDir tmp;
		const auto src = tmp.path/"source.iso", target = tmp.path/"regular-file";
		writeFile(target, "sentinel"); writeFile(src, "invalid");
		std::vector<ProgressInfo> progress;
		progress.emplace_back("source.iso", target.string(), "test", src.string());
		CHECK(!writeIsoToDevice(src.string(), target.string(), 0, progress));
		CHECK(progress[0].failed && !progress[0].completed && readFile(target) == "sentinel");
		// A valid non-Windows signature reaches the device ioctl, which must fail on a regular file.
		std::string image(65536, '\0'); image.replace(32768, 6, "\001CD001", 6); writeFile(src, image);
		progress[0].failed = false;
		CHECK(!writeIsoToDevice(src.string(), target.string(), 0, progress));
		CHECK(progress[0].failed && !progress[0].completed && readFile(target) == "sentinel");
		// Exercise the actual Windows writer copy engine on ordinary files only.
		using write2usb_detail::IsoCopyEntry; using write2usb_detail::IsoType;
		using windowsWriter_engine::copy::processEntries;
		const auto fat = tmp.path/"fat", ntfs = tmp.path/"ntfs", empty = tmp.path/"empty";
		writeFile(empty, ""); std::vector<char> buf(4096); std::atomic<std::uint64_t> total{0};
		const IsoCopyEntry entries[]{{{}, fat/"empty-dir", 0, true}, {src, fat/"boot/boot.wim", image.size(), false},
			{src, ntfs/"sources/install.wim", image.size(), false}, {empty, ntfs/"empty", 0, false}};
		// A regular file blocking a required directory must survive the failed copy.
		CHECK(!processEntries(std::array{IsoCopyEntry{src, target/"boot.wim", image.size(), false}},
			IsoType::FatOnly, "", buf.size(), buf.data(), total));
		CHECK(total == 0);
		CHECK(readFile(target) == "sentinel");
		windowsWriter_engine::copy::CopyChecksums checksums;
		CHECK(processEntries(entries, IsoType::WindowsInstall, ntfs.string(), buf.size(), buf.data(), total, windowsWriter_engine::copy::CopyOptions{.checksums = &checksums}));
		usb_verify::Checksum64 expected; expected.update(image.data(), image.size());
		CHECK(std::ranges::equal(checksums.view(), std::array<std::uint64_t, 3>{expected.value, expected.value, 0}));
		CHECK(fs::is_directory(fat/"empty-dir") && readFile(fat/"boot/boot.wim") == image && readFile(ntfs/"sources/install.wim") == image);
		CHECK(fs::file_size(ntfs/"empty") == 0 && total == 2*image.size());
		ProgressInfo verification("source.iso", "fixture", "test", src.string());
		usb_verify::ReadbackProgress readback(verification, 2*image.size());
		CHECK(usb_verify::verifyFile(fat/"boot/boot.wim", image.size(), checksums[0], buf.data(), buf.size(), readback));
		CHECK(usb_verify::verifyFile(ntfs/"sources/install.wim", image.size(), checksums[1], buf.data(), buf.size(), readback));
		CHECK(usb_verify::verifyFile(ntfs/"empty", 0, checksums[2], buf.data(), buf.size(), readback));
		CHECK(verification.bytesVerified == 2*image.size());
		image.back() ^= 1; writeFile(ntfs/"sources/install.wim", image); image.back() ^= 1;
		CHECK(!usb_verify::verifyFile(ntfs/"sources/install.wim", image.size(), checksums[1], buf.data(), buf.size(), readback));
		// Early EOF after one full chunk: incomplete destination is truncated.
		total = 0; CHECK(!processEntries(std::array{IsoCopyEntry{src, fat/"short", image.size()+1, false}}, IsoType::FatOnly, "", buf.size(), buf.data(), total));
		CHECK(fs::file_size(fat/"short") == 0 && total == image.size());
		total = 0; CHECK(!processEntries(std::array{IsoCopyEntry{tmp.path/"missing", fat/"missing", 1, false}}, IsoType::FatOnly, "", buf.size(), buf.data(), total));
		CHECK(total == 0 && !fs::exists(fat/"missing"));

		struct Reset {
			/**
			 * @brief Clear the temporary test overrides on scope exit.
			 */
			~Reset() {

				GlobalState::g_operationCancelled = false;

			} } reset;

		GlobalState::g_operationCancelled = true;
		CHECK(!processEntries(std::array{IsoCopyEntry{src, fat/"cancelled", image.size(), false}}, IsoType::FatOnly, "", buf.size(), buf.data(), total));
		CHECK(total == 0 && !fs::exists(fat/"cancelled"));

	}

}
