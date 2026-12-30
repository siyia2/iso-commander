// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file usbUtilities.cpp
 * @brief Checks ISO detection, CRC-64 verification, progress state and aligned buffers.
 */

#include "../common/testHarness.h"

import isocmd.backend.write2usb.iso.detection;
import isocmd.backend.write2usb.support.alignedBuffer;
import isocmd.backend.write2usb.state.task;
import isocmd.backend.write2usb.support.checksum;
import isocmd.backend.infra.cancellation;

namespace isocmd_tests {
	/**
	 * @brief Exercise ISO signature detection.
	 */
	void isoType() {
		TempDir tmp;
		const auto path = tmp.path / "fixture.iso";
		const auto check = [&](const std::string& bytes, bool optical, bool windows) {
			{ std::ofstream out(path, std::ios::binary | std::ios::trunc); out.write(bytes.data(), bytes.size()); CHECK(out.good()); }
			ReadFd f(path);
			CHECK(iso_detect::hasIso9660OrUdfDescriptor(f.fd) == optical);
			CHECK(iso_detect::hasWindowsInstallSignatures(f.fd, static_cast<posix::off_t>(bytes.size())) == windows);
		};
		check("tiny", false, false);
		std::string bytes(65536, '\0');
		check(bytes, false, false);
		bytes.replace(32768, 6, "\001CD001", 6);
		check(bytes, true, false);
		bytes.replace(40000, 8, "BOOT.WIM");
		check(bytes, true, false);
		bytes.replace(41000, 11, "BootMgr.EFI");
		check(bytes, true, true);
		bytes.replace(32768, 6, "\002CD001", 6);
		check(bytes, false, false);
		bytes.replace(32768, 6, "\000NSR03", 6);
		check(bytes, true, true);
		std::string udf(65536, '\0');
		udf.replace(32768, 6, "\000BEA01", 6);
		udf.replace(34816, 6, "\000NSR02", 6);
		check(udf, true, false);
		for (bool little : {true, false}) {
			std::string encoded(65536, '\0');
			encoded.replace(32768, 6, "\001CD001", 6);
			const auto encode = [little](std::string_view s) {
				std::string result;
				for (char c : s) { result += little ? c : '\0'; result += little ? '\0' : c; }
				return result;
			};
			encoded.replace(40000, 16, encode("BOOT.WIM"));
			encoded.replace(41000, 14, encode("bootmgr"));
			check(encoded, true, true);

			// Nonzero padding distinguishes the two byte orders. Place B at
			// every SIMD offset and finish the other name in a short tail.
			const auto image = encode("BOOT.WIM");
			const auto manager = encode("bootmgr");
			encoded.resize(40000);
			encoded.resize(65535, 'x');
			encoded.replace(encoded.size() - manager.size(), manager.size(), manager);
			for (std::size_t offset = 0; offset < 16; ++offset) {
				encoded.replace(39999, 34, 34, 'x');
				const auto start = 40000 + offset - (little ? 0 : 1);
				encoded.replace(start, image.size(), image);
				check(encoded, true, true);
				encoded[start + (little ? image.size() - 1 : 0)] = 'x';
				check(encoded, true, false);
			}
		}


		constexpr std::size_t window = 8 * 1024 * 1024;
		std::string boundary(window + 16, '\0');
		boundary.replace(32768, 6, "\001CD001", 6);
		boundary.replace(40000, 7, "bootmgr");
		boundary.replace(window - 8, 8, "boot.wim");
		check(boundary, true, true);
		boundary.replace(window - 8, 8, std::string(8, '\0'));
		boundary.replace(window - 7, 8, "boot.wim");
		check(boundary, true, false);
		boundary.replace(window - 7, 8, std::string(8, '\0'));
		boundary.replace(window, 8, "boot.wim");
		check(boundary, true, false);
	}

	/** @brief Independent bitwise CRC-64/ECMA-182 reference. */
	static std::uint64_t referenceChecksum(const char* data, std::size_t size) {
		std::uint64_t reference = 0;
		for (std::size_t i = 0; i < size; ++i) {
			reference ^= static_cast<std::uint64_t>(static_cast<unsigned char>(data[i])) << 56;
			for (int bit = 0; bit < 8; ++bit) {
				reference = (reference << 1) ^ ((reference >> 63) ? 0x42F0E1EBA9EA3693ULL : 0);
			}
		}
		return reference;
	}

	/** @brief Compare whole and incremental hardware updates with the bitwise oracle. */
	static void checkChecksumInput(const char* data, std::size_t size) {
		const auto reference = referenceChecksum(data, size);
		usb_verify::Checksum64 whole, pieces;
		whole.update(data, size);
		for (std::size_t pos = 0, step = 1; pos < size; step = step * 3 + 5) {
			const auto count = std::min(step, size - pos);
			pieces.update(data + pos, count);
			pos += count;
		}
		pieces.update(data, 0);
		CHECK(whole.value == reference);
		CHECK(pieces.value == reference);
	}

	/** @brief Exercise folding boundaries, all alignment offsets and USB-sized buffers. */
	static void checkChecksumFolding() {
		constexpr std::size_t bufferSize = 4 * 1024 * 1024;
		std::string payload(bufferSize + 16, '\0');
		for (std::size_t i = 0; i < payload.size(); ++i) {
			payload[i] = static_cast<char>(i * 131 + (i >> 8) * 7 + 3);
		}
		for (std::size_t offset = 0; offset < 16; ++offset) {
			for (std::size_t n = 0; n <= 256; ++n) {
				checkChecksumInput(payload.data() + offset, n);
			}
		}
		for (const std::size_t n : {257u, 4096u, 4099u, 20011u}) {
			checkChecksumInput(payload.data(), n);
		}
		checkChecksumInput(payload.data(), bufferSize);
		checkChecksumInput(payload.data() + 1, bufferSize + 1);
	}

	/** @brief Check unavailable verification without losing completed write state. */
	static void checkUnavailableVerification() {
		using namespace usb_verify;
		ProgressInfo unsupported("test", "fixture", "9 B", "source");
		CHECK(checkVerificationSupport(unsupported, false));
		CHECK(!unsupported.failed && !unsupported.verificationUnavailable && !unsupported.verifying);
		unsupported.verifyRequested = true;
		unsupported.writeCompleted = true;
		unsupported.progress = 99;
		unsupported.bytesWritten = 9;
		CHECK(checkVerificationSupport(unsupported, true));
		CHECK(!unsupported.failed && !unsupported.verificationUnavailable);
		CHECK(!checkVerificationSupport(unsupported, false));
		CHECK(!unsupported.failed && unsupported.verificationUnavailable && unsupported.completed);
		CHECK(unsupported.writeCompleted && !unsupported.verifying && unsupported.bytesWritten == 9);
		ProgressInfo moved(std::move(unsupported));
		CHECK(moved.verificationUnavailable && !moved.failed && moved.completed && moved.writeCompleted);
		CHECK(moved.progress == 100 && moved.bytesVerified == 0 && !moved.readbackComplete);
	}

	/** @brief Check the standard CRC-64 vector and incremental updates. */
	static void checkChecksumVector() {
		using namespace usb_verify;
		Checksum64 crc;
		crc.update("123456789", 9);
		CHECK(crc.value == 0x6C40DF5F0B497347ULL);
		Checksum64 split;
		split.update("1234", 4); split.update("56789", 5);
		CHECK(split.value == crc.value);
		CHECK(Checksum64{}.value == 0);

	}

	/** @brief Check successful readback and progress completion. */
	static void checkSuccessfulReadback(const fs::path& path) {
		using namespace usb_verify;
		writeFile(path, "123456789");
		ProgressInfo row("test", "fixture", "9 B", "source");
		row.bytesWritten = 9;
		row.speed = 25.0;
		row.verificationSpeed = 100.0;
		char buffer[4];
		ReadbackProgress readback(row, 9);
		CHECK(row.verifying && row.progress == 0 && !row.completed);
		CHECK(row.speed == 25.0 && row.verificationSpeed == 0.0);
		CHECK(verifyFile(path, 9, 0x6C40DF5F0B497347ULL, buffer, sizeof buffer, readback));
		CHECK(row.bytesVerified == 9 && row.bytesWritten == 9 && row.progress == 99 && !row.completed);
		CHECK(readback.finish());
		CHECK(row.completed && row.progress == 100 && row.speed == 25.0);

	}

	/** @brief Check mismatches, incomplete readback and invalid input. */
	static void checkFailedReadback(const fs::path& path) {
		using namespace usb_verify;
		char buffer[4];
		ProgressInfo bad("test", "fixture", "9 B", "source");
		ReadbackProgress badProgress(bad, 9);
		writeFile(path, "123456788");
		CHECK(!verifyFile(path, 9, 0x6C40DF5F0B497347ULL, buffer, sizeof buffer, badProgress));
		CHECK(!bad.completed && bad.progress < 100);
		CHECK(bad.readbackComplete && bad.bytesVerified == 9);
		ProgressInfo partial("test", "fixture", "100 B", "source");
		ReadbackProgress incomplete(partial, 100);
		incomplete.record(99);
		CHECK(partial.progress == 99 && !partial.readbackComplete);
		writeFile(path, "12345678");
		CHECK(!verifyFile(path, 9, 0x6C40DF5F0B497347ULL, buffer, sizeof buffer, badProgress));
		writeFile(path, "");
		CHECK(verifyFile(path, 0, 0, buffer, sizeof buffer, badProgress));
		CHECK(!verifyFile(path, 0, 1, buffer, sizeof buffer, badProgress));
		const auto link = path.parent_path() / "symlink";
		fs::create_symlink(path, link);
		CHECK(!verifyFile(link, 0, 0, buffer, sizeof buffer, badProgress));

		struct Reset {
			// Clear the temporary test overrides on scope exit.
			~Reset() {
				GlobalState::g_operationCancelled = false;
			} } reset;

		GlobalState::g_operationCancelled = true;
		CHECK(!verifyFile(path, 0, 0, buffer, sizeof buffer, badProgress));
	}

	/** @brief Check CRC-64 calculation and readback verification outcomes. */
	void checksumVerification() {
		checkUnavailableVerification();
		if (!usb_verify::checksumSupported()) {
			return;
		}
		checkChecksumVector();
		checkChecksumFolding();
		TempDir tmp;
		const auto path = tmp.path / "payload";
		checkSuccessfulReadback(path);
		checkFailedReadback(path);
	}

	/**
	 * @brief Checks that readback cancellation survives resetting the UI cancellation flag.
	 */
	void latchedReadbackCancellation() {
		using namespace usb_verify;
		TempDir tmp;
		const auto path = tmp.path / "payload";
		writeFile(path, "123456789");
		ProgressInfo row("test", "fixture", "9 B", "source");
		std::stop_source stop;
		row.cancelToken = stop.get_token();
		row.bufferedWrites = true;
		row.target.sequence = 42;
		ProgressInfo moved(std::move(row));
		row = std::move(moved);
		CHECK(row.cancelToken.stop_possible() && row.bufferedWrites == true);
		CHECK(row.target.sequence == 42);
		GlobalState::g_operationCancelled = true;
		stop.request_stop();
		GlobalState::g_operationCancelled = false;
		CHECK(row.cancelToken.stop_requested());
		ReadbackProgress cancelled(row, 9);
		char buffer[4];
		CHECK(!verifyFile(path, 9, 0x6C40DF5F0B497347ULL, buffer, sizeof buffer, cancelled));
		CHECK(!cancelled.finish() && row.bytesVerified == 0 && !row.completed);
		std::stop_source fresh;
		row.cancelToken = fresh.get_token();
		ReadbackProgress active(row, 9);
		if (checksumSupported()) {
			CHECK(verifyFile(path, 9, 0x6C40DF5F0B497347ULL, buffer, sizeof buffer, active));
			CHECK(active.finish() && row.completed);
		}
	}

	/**
	 * @brief Check initial row fields and write-completion flags.
	 */
	static void checkProgressRows(const std::vector<ProgressInfo>& progress) {
		for (int i = 0; i < 4096; ++i) {
			const auto& p = progress[i];
			CHECK(p.filename == std::to_string(i) && p.device == "fake-device" && p.sourcePath == "source.iso" && p.totalSize == "4 MiB");
			CHECK(p.completed.load() == (i % 2 == 0) && p.failed.load() == (i % 3 == 0));
			CHECK(p.readbackComplete.load() == (i % 7 == 0));
			CHECK(p.writeCompleted.load() == (i % 5 == 0));
			CHECK(p.verifyRequested == (i % 2 == 0) && p.verifying.load() == (i % 3 == 0) && p.bytesVerified.load() == i * 128u);
			CHECK(p.bytesWritten.load() == i * 4096u && p.progress.load() == i % 101 && p.speed.load() == i * 0.5);
			CHECK(p.verificationSpeed.load() == i * 0.25);
		}
	}

	/**
	 * @brief Verify that moving an inactive row preserves its counters and metadata.
	 */
	static void checkProgressMove(std::vector<ProgressInfo>& progress) {
		ProgressInfo target("", "", "", "");
		target = std::move(progress.back());
		CHECK(target.filename == "4095" && target.bytesWritten.load() == 4095u * 4096u);
		CHECK(!target.verifyRequested && target.verifying && target.bytesVerified == 4095u * 128u);
		CHECK(target.readbackComplete);
		CHECK(target.writeCompleted && target.verificationSpeed == 4095 * 0.25);
		auto& alias = target; target = std::move(alias);
		CHECK(target.filename == "4095" && target.progress.load() == 4095 % 101);
	}

	/**
	 * @brief Exercise progress state and aligned buffers.
	 */
	void progressAndBuffer() {
		CHECK(makeIsoInfo("test.iso", "test.iso", 0).sizeStr == "0.00 B");
		CHECK(makeIsoInfo("test.iso", "test.iso", 1280ULL << 20).sizeStr == "1.25 GiB");

		std::vector<ProgressInfo> progress;
		for (int i = 0; i < 4096; ++i) {
			progress.emplace_back(std::to_string(i), "fake-device", "4 MiB", "source.iso");
			auto& p = progress.back();
			p.completed = i % 2 == 0; p.failed = i % 3 == 0;
			p.readbackComplete = i % 7 == 0;
			p.writeCompleted = i % 5 == 0;
			p.verifyRequested = i % 2 == 0; p.verifying = i % 3 == 0; p.bytesVerified = i * 128u;
			p.bytesWritten = i * 4096u; p.progress = i % 101; p.speed = i * 0.5; p.verificationSpeed = i * 0.25;
		}
		checkProgressRows(progress);
		checkProgressMove(progress);
		for (std::size_t alignment : {512, 4096}) {
			AlignedBuffer buffer(8193, alignment);
			CHECK(buffer.ok() && buffer.size == 8193);
			CHECK(reinterpret_cast<std::uintptr_t>(buffer.data) % alignment == 0);
			std::fill_n(buffer.data, buffer.size, char{0x5a});
			CHECK(std::all_of(buffer.data, buffer.data + buffer.size,
				[](char value) { return value == 0x5a; }));
		}
	}
} // namespace isocmd_tests
