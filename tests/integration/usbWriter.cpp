// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file usbWriter.cpp
 * @brief Tests USB writer validation and Windows copy behavior using regular files.
 */

#include "../common/testHarness.h"

import isocmd.backend.infra.cancellation;
import isocmd.backend.write2usb.iso.writer;
import isocmd.backend.write2usb.state.task;
import isocmd.backend.write2usb.windows.engine;
import isocmd.backend.write2usb.support.checksum;

namespace isocmd_tests {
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
		const std::vector<IsoCopyEntry> entries{{{}, fat/"empty-dir", 0, true}, {src, fat/"boot/boot.wim", image.size(), false},
			{src, ntfs/"sources/install.wim", image.size(), false}, {empty, ntfs/"empty", 0, false}};
		std::vector<std::uint64_t> checksums;
		CHECK(processEntries(entries, IsoType::WindowsInstall, ntfs.string(), buf.size(), buf.data(), total, windowsWriter_engine::copy::CopyOptions{.checksums = usb_verify::checksumSupported() ? &checksums : nullptr}));
		CHECK(fs::is_directory(fat/"empty-dir") && readFile(fat/"boot/boot.wim") == image && readFile(ntfs/"sources/install.wim") == image);
		CHECK(fs::file_size(ntfs/"empty") == 0 && total == 2*image.size());
		if (usb_verify::checksumSupported()) {
			usb_verify::Checksum64 expected; expected.update(image.data(), image.size());
			CHECK(checksums == std::vector<std::uint64_t>({expected.value, expected.value, 0}));
			ProgressInfo verification("source.iso", "fixture", "test", src.string());
			usb_verify::ReadbackProgress readback(verification, 2*image.size());
			CHECK(usb_verify::verifyFile(fat/"boot/boot.wim", image.size(), checksums[0], buf.data(), buf.size(), readback));
			CHECK(usb_verify::verifyFile(ntfs/"sources/install.wim", image.size(), checksums[1], buf.data(), buf.size(), readback));
			CHECK(usb_verify::verifyFile(ntfs/"empty", 0, checksums[2], buf.data(), buf.size(), readback));
			CHECK(verification.bytesVerified == 2*image.size());
			image.back() ^= 1; writeFile(ntfs/"sources/install.wim", image); image.back() ^= 1;
			CHECK(!usb_verify::verifyFile(ntfs/"sources/install.wim", image.size(), checksums[1], buf.data(), buf.size(), readback));
		} else {
			CHECK(checksums.empty());
		}
		// Early EOF after one full chunk: incomplete destination is truncated.
		total = 0; CHECK(!processEntries({{src, fat/"short", image.size()+1, false}}, IsoType::FatOnly, "", buf.size(), buf.data(), total));
		CHECK(fs::file_size(fat/"short") == 0 && total == image.size());
		total = 0; CHECK(!processEntries({{tmp.path/"missing", fat/"missing", 1, false}}, IsoType::FatOnly, "", buf.size(), buf.data(), total));
		CHECK(total == 0 && !fs::exists(fat/"missing"));

		struct Reset {
			// Clear the temporary test overrides on scope exit.
			~Reset() {
				GlobalState::g_operationCancelled = false;
			} } reset;

		GlobalState::g_operationCancelled = true;
		CHECK(!processEntries({{src, fat/"cancelled", image.size(), false}}, IsoType::FatOnly, "", buf.size(), buf.data(), total));
		CHECK(total == 0 && !fs::exists(fat/"cancelled"));
	}
} // namespace isocmd_tests

namespace isocmd_tests {
	/** @brief Exercise the pre-wipe estimator without allocating multi-gigabyte files. */
	void windowsCapacity() {
		using namespace write2usb_detail;
		constexpr auto mib = 1024ULL * 1024;
		constexpr auto full = IsoType::WindowsInstall, single = IsoType::FatOnly;
		std::vector<IsoCopyEntry> fat{{{}, {}, 128 * mib, false}};
		std::vector<IsoCopyEntry> ntfs{{{}, {}, 220 * mib, false}};
		CHECK(payloadFits(full, 1280 * mib, fat, ntfs));
		CHECK(!payloadFits(full, 1026 * mib, fat, ntfs));
		ntfs.front().size = 255 * mib;
		CHECK(!payloadFits(full, 1280 * mib, fat, ntfs));
		ntfs.front().size = 250 * mib;
		CHECK(!payloadFits(full, 1280 * mib, fat, ntfs));
		ntfs.front().size = 128 * mib;
		fat.push_back({{}, {}, 900 * mib, false});
		CHECK(!payloadFits(full, 8192 * mib, fat, ntfs));
		fat.resize(1);
		fat.front().size = 0xffffffffULL;
		CHECK(payloadFits(single, 8192 * mib, fat, {}));
		++fat.front().size;
		CHECK(!payloadFits(single, 8192 * mib, fat, {}));
		fat.front().size = 100 * mib;
		CHECK(!payloadFits(single, 103 * mib, fat, {}));
		ntfs.front().size = std::numeric_limits<std::uint64_t>::max();
		CHECK(!payloadFits(full, 8192 * mib, fat, ntfs));

		// Two MiB of partition overhead put the volume boundary at 8194 MiB.
		fat.assign(20000, IsoCopyEntry{{}, {}, 1024, false});
		fat.push_back({{}, {}, 3800 * mib, false});
		fat.push_back({{}, {}, 3800 * mib, false});
		for (auto size : {8193, 8194, 8195, 8400}) {
			CHECK(!payloadFits(single, size * mib, fat, {}));
		}
		CHECK(payloadFits(single, 8500 * mib, fat, {}));
		fat.pop_back();
		CHECK(payloadFits(single, 8194 * mib, fat, {}));
		CHECK(payloadFits(single, 8195 * mib, fat, {}));
	}
} // namespace isocmd_tests
