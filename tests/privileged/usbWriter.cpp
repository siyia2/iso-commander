// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file usbWriter.cpp
 * @brief Tests raw USB writes and injected I/O faults on verified disposable loop devices.
 */

#include "../common/ioFaults.h"

import isocmd.backend.write2usb.iso.writer;
import isocmd.backend.write2usb.state.task;
import isocmd.backend.write2usb.support.checksum;
import isocmd.backend.infra.cancellation;

using namespace isocmd_tests;
namespace isocmd_tests {
	TargetSnapshot targetRaces(const fs::path& iso, const std::string& device, int pinned);
	/**
	 * @brief Checks a real mount and unmount using the private namespace fixture.
	 */
	int mountTest();

	/** @brief Checks the mount requests made for each disk image layout. */
	int detectionTest();

	/**
	 * @brief Runs the selected Windows layout and write mode against a validated disposable loop.
	 */
	int windowsWriterTest(const std::string& loop, const std::string& layout, const std::string& mode);
} // namespace isocmd_tests

namespace {
	using namespace io_faults;

	/**
	 * @brief Request cancellation during a raw write fixture.
	 */
	void cancelRawWrite() {
		GlobalState::g_operationCancelled = true;
	}

	/**
	 * The raw writer must stop even if the UI flag is reset inside an I/O
	 * callback, before the next write or verification read can be issued.
	 */
	std::stop_source rawBatchCancellation;

	/**
	 * @brief Latch batch cancellation and immediately reset the global cancellation flag.
	 */
	void cancelRawBatchAndReset() {
		GlobalState::g_operationCancelled = true;
		rawBatchCancellation.request_stop();
		GlobalState::g_operationCancelled = false;
	}

	/**
	 * @brief Compare the target bytes with the original image payload.
	 */
	static void checkRawTransfers(const auto& run, const Identity& input, const Identity& output, std::size_t sector, std::size_t chunk, const std::string& paddedImage) {
		{
			Plan p;
			p[Call::Read].set(input, {error(posix::kEINTR), shortTransfer(137), shortTransfer(901)});
			run("EINTR and short reads", p, true, false, paddedImage.size());
		}
		{
			Plan p;
			p[Call::Write].set(output, {error(posix::kEINTR), shortTransfer(sector), shortTransfer(sector)});
			run("EINTR and aligned short writes", p, true, false, paddedImage.size());
		}
		{
			Plan p;
			p[Call::Read].set(input, {{}, shortTransfer(137), error(posix::kEIO)});
			run("read EIO after a full chunk", p, false, false, chunk);
		}
		{
			Plan p;
			p[Call::Read].set(input, {{}, shortTransfer(137), zero()});
			run("premature EOF after a full chunk", p, false, false, chunk);
		}
		for (const auto& [name, fault] : std::initializer_list<std::pair<const char*, Step>>{
			{"write EIO after partial write", error(posix::kEIO)},
			{"write ENOSPC after partial write", error(posix::kENOSPC)},
			{"zero-byte write after partial write", zero()}}) {
			Plan p;
			p[Call::Write].set(output, {shortTransfer(sector), fault});
			run(name, p, false, false, sector);
		}
		{
			Plan p;
			p[Call::Fsync].set(output, {error(posix::kEIO)});
			run("final fsync EIO", p, false, false, paddedImage.size());
		}
		{
			Plan p;
			p[Call::Write].set(output, {cancelAfterShort(sector, cancelRawWrite)});
			run("cancellation during an active write", p, false, true, sector);
		}
	}

	/**
	 * @brief Check recovery after a partial direct write requires a restart.
	 */
	static void checkDirectWriteRestarts(const auto& run, const Identity& output, std::size_t sector, const std::string& paddedImage) {
		{
			Plan p;
			p[Call::Write].set(output, {unalignedDirectShort(sector)});
			run("recover unaligned O_DIRECT short write", p, true, false, paddedImage.size(), 1, 1);
		}
		{
			Plan p;
			// First complete chunk and then a sector of the next chunk land normally.
			// An unaligned return must not corrupt an earlier chunk or double-count it.
			p[Call::Write].set(output, {{}, shortTransfer(sector), unalignedDirectShort(sector)});
			run("recover unaligned O_DIRECT short write after progress", p, true, false, paddedImage.size(), 1, 1);
		}
		{
			Plan p;
			// The ninth unaligned result exhausts the eight allowed restarts.
			p[Call::Write].set(output, {
				unalignedDirectShort(sector), unalignedDirectShort(sector), unalignedDirectShort(sector),
				unalignedDirectShort(sector), unalignedDirectShort(sector), unalignedDirectShort(sector),
				unalignedDirectShort(sector), unalignedDirectShort(sector), unalignedDirectShort(sector)});
			run("unaligned O_DIRECT restart limit", p, false, false, sector, 0, 9);
		}
	}

	/**
	 * @brief Verify resource cleanup on raw transfer failures.
	 */
	static void checkRawCleanup(const auto& run, const Identity& output, std::size_t sector, const std::string& paddedImage) {
		{
			Plan p;
			p[Call::Fsync].set(output, {error(posix::kEINTR), error(posix::kEINTR), {}});
			run("final fsync retries EINTR", p, true, false, paddedImage.size(), 3);
		}
		{
			Plan p;
			p[Call::Fsync].set(output, {error(posix::kEINTR), error(posix::kEIO)});
			run("final fsync EINTR followed by hard error", p, false, false, paddedImage.size(), 2);
		}
		{
			Plan p;
			p[Call::Write].set(output, {shortTransfer(sector), error(posix::kEIO)});
			p[Call::Close].set(output, {error(posix::kEIO)});
			run("close EIO after failed write", p, false, false, sector, 0, 0, 1);
		}
		{
			Plan clean;
			run("clean write after injected failures", clean, true, false, paddedImage.size());
		}
	}

	/**
	 * @brief Verify detection of readback corruption on the disposable target.
	 */
	static void checkRawVerification(const auto& run, const Identity& output, std::size_t sector, const std::string& paddedImage) {
		{
			Plan p;
			p[Call::Read].set(output, {error(posix::kEINTR), shortTransfer(sector)});
			run("verified direct readback with EINTR and short read", p, true, false, paddedImage.size(), 1, 0, 0, true);
		}
		{
			Plan p;
			p[Call::Read].set(output, {corruptRead()});
			run("verification detects corrupted readback", p, false, false, paddedImage.size(), 1, 0, 0, true);
		}
		{
			Plan p;
			p[Call::Read].set(output, {error(posix::kEIO)});
			run("verification readback EIO", p, false, false, paddedImage.size(), 1, 0, 0, true);
		}
		{
			Plan p;
			p[Call::Read].set(output, {cancelAfterShort(sector, cancelRawWrite)});
			run("cancellation during verification", p, false, true, paddedImage.size(), 1, 0, 0, true);
		}
	}

	/**
	 * @brief Check the final flags for each raw write outcome.
	 */
	static void checkRawStatus(const ProgressInfo& row, bool success, bool cancelled, bool verify, std::size_t written, std::size_t paddedSize) {
		CHECK(row.completed.load() == success);
		CHECK(row.writeCompleted.load() == (success || (verify && written == paddedSize)));
		CHECK(row.failed.load() == (!success && !cancelled));
		CHECK(GlobalState::g_operationCancelled.load() == cancelled);
		const bool unavailable = verify && !usb_verify::checksumSupported();
		CHECK(row.verificationUnavailable == (success && unavailable));
		if (unavailable) {
			CHECK(!row.verifying && row.bytesVerified == 0);
		} else if (verify && written == paddedSize) {
			CHECK(row.verifying);
			if (success) {
				CHECK(row.bytesVerified == paddedSize);
			}
		}
	}

	/**
	 * @brief Check reported transfer counts against the raw bytes written.
	 */
	static void checkRawAccounting(Plan& plan, const ProgressInfo& row, bool success, bool cancelled, std::size_t written, std::size_t paddedSize, std::size_t actualSize, std::optional<std::size_t> syncCalls) {
		CHECK(plan[Call::Fsync].calls.load() == syncCalls.value_or(
			written == paddedSize && !cancelled ? 1u : 0u));
		CHECK(row.bytesWritten.load() <= std::min(written, actualSize));
		if (success) {
			CHECK(row.progress.load() == 100);
			CHECK(row.bytesWritten.load() == actualSize);
		} else {
			CHECK(row.progress.load() < 100);
		}
	}

	/**
	 * @brief Verify that a raw worker retains the batch stop request after a global reset.
	 */
	void checkRawLatchedCancellation(const fs::path& src, const std::string& device,
		const Identity& output, std::size_t sector,
		const auto& resetDevice, const auto& checkDevice) {
		rawBatchCancellation = std::stop_source{};
		GlobalState::g_operationCancelled = false;
		resetDevice();
		std::vector<ProgressInfo> progress;
		progress.emplace_back("source.iso", device, "test", src.string());
		progress[0].cancelToken = rawBatchCancellation.get_token();
		Plan plan;
		plan[Call::Write].set(output, {cancelAfterShort(sector, cancelRawBatchAndReset)});
		plan[Call::Fsync].set(output, {});
		{
			Scope scope(plan);
			CHECK(!writeIsoToDevice(src.string(), device, 0, progress));
		}
		CHECK(!GlobalState::g_operationCancelled && progress[0].cancelToken.stop_requested());
		CHECK(!progress[0].completed && !progress[0].failed);
		CHECK(plan[Call::Write].calls.load() == 1 && plan[Call::Fsync].calls.load() == 0);
		checkDevice(sector);
		std::cout << "PASS: raw I/O: latched cancellation survives UI reset\n";
	}

	/** @brief Append nonzero bytes after the writer has captured the source size. */
	void growRawSource() {
		std::ofstream out("source.iso", std::ios::binary | std::ios::app);
		const std::string extra(8192, '\x7f');
		out.write(extra.data(), static_cast<std::streamsize>(extra.size()));
		out.close();
		CHECK(out.good());
	}

	/** @brief Restore the disposable target sentinel before each fault case. */
	static void resetRawDevice(int fd, const std::string& sentinel) {
		std::size_t done = 0;
		while (done < sentinel.size()) {
			const auto n = posix::pwrite(fd, sentinel.data() + done, sentinel.size() - done, done);
			if (n < 0 && posix::error() == posix::kEINTR) {
				continue;
			}
			CHECK(n > 0); done += static_cast<std::size_t>(n);
		}
		CHECK(posix::fsync(fd) == 0);
	}

	/** @brief Check written bytes and the untouched sentinel tail. */
	static void checkRawDevice(int fd, const std::string& sentinel, const std::string& paddedImage, std::size_t written) {
		CHECK(written <= paddedImage.size());
		std::string actual(sentinel.size(), '\0');
		std::size_t done = 0;
		while (done < actual.size()) {
			const auto n = posix::pread(fd, actual.data() + done, actual.size() - done, done);
			if (n < 0 && posix::error() == posix::kEINTR) {
				continue;
			}
			CHECK(n > 0); done += static_cast<std::size_t>(n);
		}
		std::string expected = sentinel;
		expected.replace(0, written, paddedImage, 0, written);
		CHECK(actual == expected);
	}

	/**
	 * Called only after the existing privileged fixture has pinned the loop device
	 * and verified its exact root-owned disposable backing inode and capacity.
	 */
	/**
	 * @brief Exercise raw writer recovery with injected syscall failures.
	 */
	void rawIoFaults(const fs::path& src, const std::string& device, int pinned,
		std::size_t sector, const std::string& paddedImage) {
		ReadFd inputFd(src);
		const Identity input(inputFd.fd), output(pinned);
		struct WritableFd {
			int fd;

			// Close the writable test descriptor.
			~WritableFd() {
				if (fd >= 0) {
					posix::close(fd);
				}
			}
		} seedFd{posix::open(device.c_str(), posix::kO_RDWR | posix::kO_CLOEXEC | posix::kO_NOFOLLOW)};
		CHECK(seedFd.fd >= 0 && output.matches(seedFd.fd));
		const std::size_t actualSize = fs::file_size(src);
		const std::size_t chunk = (4 * 1024 * 1024 / sector) * sector;
		CHECK(chunk > sector && paddedImage.size() > chunk);
		const std::string sentinel(paddedImage.size() + sector, '\x5a');
		auto resetDevice = [&] { resetRawDevice(seedFd.fd, sentinel); };
		auto checkDevice = [&](std::size_t written) { checkRawDevice(pinned, sentinel, paddedImage, written); };
		int failures = 0;
		auto run = [&](const char* name, Plan& plan, bool success, bool cancelled, std::size_t written,
		               std::optional<std::size_t> syncCalls = {}, std::size_t unalignedEffects = 0,
		               std::size_t closeEffects = 0, bool verify = false) {
			try {
				struct Reset {
					// Clear the temporary test overrides on scope exit.
					~Reset() {
						GlobalState::g_operationCancelled = false;
					} } reset;

				GlobalState::g_operationCancelled = false;
				resetDevice();
				// Count real final flushes even in cases that do not inject a sync fault.
				if (!plan[Call::Fsync].target) {
					plan[Call::Fsync].set(output, {});
				}
				std::vector<ProgressInfo> progress;
				progress.emplace_back("source.iso", device, "test", src.string());
				progress[0].verifyRequested = verify;
				bool result;
				{
					Scope scope(plan);
					result = writeIsoToDevice(src.string(), device, 0, progress);
				}
				CHECK(plan[Call::Write].effects.load() == unalignedEffects);
				CHECK(plan[Call::Close].effects.load() == closeEffects);
				CHECK(result == success);
				for (const auto& rule : plan.rules) {
					CHECK(rule.consumed());
				}
				checkRawStatus(progress[0], success, cancelled, verify, written, paddedImage.size());
				checkRawAccounting(plan, progress[0], success, cancelled, written, paddedImage.size(), actualSize, syncCalls);
				checkDevice(written);
				std::cout << "PASS: raw I/O: " << name << '\n';
			} catch (const std::exception& e) {
				++failures;
				std::cerr << isocmd_tests::failureReport(std::format("raw I/O: {}", name), e.what());
			}
		};
		{
			Plan p;
			p[Call::Read].set(input, {});
			p[Call::Write].set(output, {});
			run("close-on-exec descriptors", p, true, false, paddedImage.size());
			for (const auto call : {Call::Read, Call::Write}) {
				CHECK(p[call].calls.load() > 0);
				const int flags = p[call].descriptorFlags.load();
				CHECK(flags >= 0 && (flags & posix::kFD_CLOEXEC));
			}
		}
		checkRawTransfers(run, input, output, sector, chunk, paddedImage);
		checkDirectWriteRestarts(run, output, sector, paddedImage);
		checkRawCleanup(run, output, sector, paddedImage);
		if (usb_verify::checksumSupported()) {
			checkRawVerification(run, output, sector, paddedImage);
		} else {
			Plan unavailable;
			unavailable[Call::Read].set(output, {});
			run("verification unavailable without readback", unavailable, true, false, paddedImage.size(), 1, 0, 0, true);
			CHECK(unavailable[Call::Read].calls == 0);
			std::cout << "SKIP: raw readback faults require hardware checksum support\n";
		}
		checkRawLatchedCancellation(src, device, output, sector, resetDevice, checkDevice);
		for (bool verify : {false, true}) {
			Plan growth;
			growth[Call::Read].set(input, {{}, observeBefore(growRawSource)});
			run(verify ? "source growth preserves zero padding with verification requested" : "source growth preserves zero padding",
				growth, true, false, paddedImage.size(), 1, 0, 0, verify);
			CHECK(fs::file_size(src) == actualSize + 8192);
			fs::resize_file(src, actualSize);
		}
		CHECK(failures == 0);
	}
} // namespace

/**
 * @brief Validates the disposable target and its backing-file metadata before any raw write.
 */
static void checkDisposableDevice(const fs::path& sandbox, const fs::path& backing, const std::string& backingName, const std::string& device, bool verifyOnly, posix::Stat& bs) {
	CHECK(fs::current_path() == sandbox);
	posix::Stat ds{}, ss{};
	CHECK(posix::lstat(sandbox.c_str(), &ss) == 0 && posix::isDirectory(ss.st_mode) && ss.st_uid == 0 && (ss.st_mode&077) == 0);
	CHECK(posix::lstat(backing.c_str(), &bs) == 0 && posix::isRegular(bs.st_mode) && bs.st_uid == 0 && bs.st_nlink == 1);
	if (verifyOnly) {
		CHECK(device == (backingName == "backing.img" ? "/dev/sdzzy" : "/dev/sdzzz"));
	} else {
		CHECK(device.starts_with("/dev/loop") && device.size()>9 &&
			std::all_of(device.begin()+9, device.end(), [](char c) {return c >= '0'&&c <= '9';}));
	}
	CHECK(posix::lstat(device.c_str(), &ds) == 0 && posix::isBlock(ds.st_mode) && posix::deviceMajor(ds.st_rdev) == 7);
}

/**
 * @brief Verify the raw writer against a disposable loop-backed target.
 */
static void checkRawWrite(const fs::path& sandbox, const std::string& device, int pinnedFd, int sector) {
	// Synthetic valid signature, deliberately not sector-aligned, crosses a 4 MiB chunk boundary.
	std::string image(5*1024*1024+37, '\0');
	for (std::size_t i = 0;i<image.size();++i) {
		image[i] = static_cast<char>(i%251);
	}
	image.replace(32768, 6, "\001CD001", 6);
	const auto src = sandbox/"source.iso"; CHECK(!fs::exists(src)); writeFile(src, image);
	const auto target = targetRaces(src, device, pinnedFd);
	std::vector<ProgressInfo> progress; progress.emplace_back("source.iso", device, "test", src.string());
	progress.front().target = target;
	CHECK(writeIsoToDevice(src.string(), device, 0, progress));
	CHECK(progress[0].completed && !progress[0].failed && progress[0].progress == 100);
	const std::size_t padded = (image.size()+sector-1)/sector*sector;
	image.resize(padded, '\0');
	std::string actual(padded, '\0');
	std::size_t done = 0;
	while (done<actual.size()) { auto n = posix::pread(pinnedFd, actual.data()+done, actual.size()-done, done); CHECK(n>0); done += static_cast<std::size_t>(n); }
	CHECK(actual == image);
	// A byte beyond the padded image must remain untouched.
	char tail = 1; CHECK(posix::pread(pinnedFd, &tail, 1, padded) == 1 && tail == 0);
	std::cout << "PASS: Linux writer on disposable loop device (data and padding)\n";
	rawIoFaults(src, device, pinnedFd, static_cast<std::size_t>(sector), image);
}

/**
 * @brief Checks the pinned loop descriptor against the expected backing file.
 */
static int checkRawLoop(int fd, const posix::Stat& bs) {
	posix::loop_info64 info{};
	CHECK(posix::ioctl(fd, posix::kLOOP_GET_STATUS64, &info) == 0 && info.lo_inode == bs.st_ino &&
		info.lo_device == static_cast<std::uint64_t>(bs.st_dev) && info.lo_offset == 0 && info.lo_sizelimit == 0);
	int sector = 0, physical = 0; CHECK(posix::ioctl(fd, posix::kBLKSSZGET, &sector) == 0 && sector>0);
	if (posix::ioctl(fd, posix::kBLKPBSZGET, &physical) == 0) {
		sector = std::max(sector, physical);
	}
	std::uint64_t capacity = 0; CHECK(posix::ioctl(fd, posix::kBLKGETSIZE64, &capacity) == 0 && capacity == static_cast<std::uint64_t>(bs.st_size));
	CHECK(capacity == 16*1024*1024);
	return sector;
}

/** @brief Validate the disposable loop and optionally run raw write tests. */
static int runRawLoopTest(char** argv, bool verifyOnly) {
	try {
		const char* env = std::getenv("ISOCMD_TEST_SANDBOX"); CHECK(env);
		const auto sandbox = fs::canonical(env);
		const std::string backingName = verifyOnly ? argv[3] : "backing.img";
		CHECK(backingName == "backing.img" || backingName == "backing2.img");
		const auto backing = sandbox/backingName;
		posix::Stat bs{};
		const std::string device = verifyOnly ? argv[2] : argv[1];
		checkDisposableDevice(sandbox, backing, backingName, device, verifyOnly, bs);
		// Keep an open descriptor to prevent automatic loop teardown/reuse.
		ReadFd pinned(device);
		const int sector = checkRawLoop(pinned.fd, bs);
		if (verifyOnly) {
			return 0;
		}
		checkRawWrite(sandbox, device, pinned.fd, sector);
		return 0;
	} catch (const std::exception& e) { std::cerr << isocmd_tests::failureReport("privileged", e.what()); return 1; }
}

/**
 * @brief Run the privileged USB tests and return their exit status.
 */
int main(int argc, char** argv) {
	// The namespace runner can verify aliases without performing any writes.
	if (posix::geteuid() != 0) {
		return 2;
	}
	if (argc == 2 && std::string_view(argv[1]) == "--mount-test") {
		return mountTest();
	}
	if (argc == 2 && std::string_view(argv[1]) == "--detection-test") {
		return detectionTest();
	}
	if (argc == 5 && std::string_view(argv[1]) == "--windows-test") {
		return windowsWriterTest(argv[2], argv[3], argv[4]);
	}
	const bool verifyOnly = argc == 4 && std::string_view(argv[1]) == "--verify-loop";
	if (argc != 2 && !verifyOnly) {
		return 2;
	}
	return runRawLoopTest(argv, verifyOnly);
}
