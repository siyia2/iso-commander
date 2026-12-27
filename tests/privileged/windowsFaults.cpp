// SPDX-License-Identifier: GPL-3.0-or-later

/** @file windowsFaults.cpp
 * @brief Inject failures into the real Windows writer inside its disposable loop fixture.
 */

#include <libmount/libmount.h>
#include <spawn.h>
#include "../common/ioFaults.h"

import isocmd.backend.infra.cancellation;
import isocmd.backend.write2usb.iso.writer;
import isocmd.backend.write2usb.state.task;
import isocmd.backend.write2usb.support.checksum;

namespace {
	using namespace isocmd_tests;
	using namespace io_faults;

	enum class Stage { Partition, FormatFat, FormatNtfs, MountNtfs, Copy, CancelCopy, Flush, Corrupt, CancelVerify };
	struct Fault {
		Stage stage;
		Plan plan;
		int hits = 0;
		std::string fat, ntfs, iso;
		int detachAttempts = 0;
	};
	thread_local Fault* activeFault = nullptr;

	/** @brief Cancel after real data has passed through the destination descriptor. */
	void cancelTransfer() {
		GlobalState::g_operationCancelled = true;
	}

	/** @brief Restrict transfer injection to the fixture's NTFS sources directory. */
	void armTransfer(Fault& fault) {
		auto& write = fault.plan[Call::Pwrite];
		auto& read = fault.plan[Call::Read];
		write.directory = read.directory = fault.ntfs + "/sources";
		switch (fault.stage) {
		case Stage::Copy: write.steps = {shortTransfer(4096), error(posix::kENOSPC)}; break;
		case Stage::CancelCopy: write.steps = {cancelAfterShort(4096, cancelTransfer)}; break;
		case Stage::Corrupt: read.steps = {corruptRead()}; break;
		case Stage::CancelVerify: read.steps = {cancelAfterShort(4096, cancelTransfer)}; break;
		default: break;
		}
	}

	/** @brief Select the exact formatter or partitioning command, including all retries. */
	bool rejectCommand(Stage stage, std::string_view command) {
		return (stage == Stage::Partition && command == "parted") ||
			(stage == Stage::FormatFat && command == "mkfs.fat") ||
			(stage == Stage::FormatNtfs && command == "mkfs.ntfs");
	}
} // namespace

extern "C" int __real_posix_spawnp(pid_t*, const char*, const posix_spawn_file_actions_t*,
	const posix_spawnattr_t*, char* const[], char* const[]);
extern "C" int __real_syncfs(int);
extern "C" int __real_mnt_context_mount(libmnt_context*);

extern "C" int __real_mnt_context_umount(libmnt_context*);

/** @brief Force the final raw detach after both libmount cleanup attempts fail. */
int windowsTestUnmount(libmnt_context* ctx) {
	if (activeFault && activeFault->stage == Stage::Flush &&
		activeFault->ntfs == mnt_context_get_target(ctx)) {
		const bool lazy = mnt_context_is_lazy(ctx);
		if (lazy == (activeFault->detachAttempts == 1)) {
			++activeFault->detachAttempts;
		}
		return -posix::kEBUSY;
	}
	return __real_mnt_context_umount(ctx);
}

/** @brief Simulate failure to start an external setup command. */
extern "C" int __wrap_posix_spawnp(pid_t* pid, const char* file, const posix_spawn_file_actions_t* actions,
	const posix_spawnattr_t* attrs, char* const args[], char* const env[]) {
	if (activeFault && rejectCommand(activeFault->stage, args[0])) {
		++activeFault->hits;
		return posix::kEIO;
	}
	return __real_posix_spawnp(pid, file, actions, attrs, args, env);
}

/** @brief Reject the last flush only after the actual FAT volume is mounted. */
extern "C" int __wrap_syncfs(int fd) {
	if (activeFault && activeFault->stage == Stage::Flush) {
		posix::Stat actual{}, fat{};
		if (posix::fstat(fd, &actual) == 0 && posix::stat(activeFault->fat.c_str(), &fat) == 0 &&
			actual.st_dev == fat.st_dev && actual.st_ino == fat.st_ino) {
			++activeFault->hits;
			posix::error() = posix::kEIO;
			return -1;
		}
	}
	return __real_syncfs(fd);
}

/** @brief Observe actual mount paths and fail NTFS only after FAT has mounted. */
int windowsTestMount(libmnt_context* ctx) {
	if (!activeFault) {
		return __real_mnt_context_mount(ctx);
	}
	auto& fault = *activeFault;
	const std::string_view path = mnt_context_get_target(ctx);
	if (path.starts_with("/tmp/win_ntfs_") && fault.stage == Stage::MountNtfs && !fault.fat.empty()) {
		fault.ntfs = path;
		++fault.hits;
		return -posix::kEIO;
	}
	const int result = __real_mnt_context_mount(ctx);
	if (result == 0 || mnt_context_get_status(ctx) == 1) {
		if (path.starts_with("/tmp/win_fat_")) {
			fault.fat = path;
		} else if (path.starts_with("/tmp/win_ntfs_")) {
			fault.ntfs = path;
			armTransfer(fault);
		} else if (path.starts_with("/tmp/win_iso_")) {
			fault.iso = path;
		}
	}
	return result;
}

namespace isocmd_tests {
	namespace {
		/** @brief Require evidence that the planned failure was reached. */
		void checkInjection(Fault& fault) {
			switch (fault.stage) {
			case Stage::Copy:
			case Stage::CancelCopy:
				CHECK(fault.plan[Call::Pwrite].calls > 0 && fault.plan[Call::Pwrite].consumed());
				break;
			case Stage::Corrupt:
			case Stage::CancelVerify:
				CHECK(fault.plan[Call::Read].calls > 0 && fault.plan[Call::Read].consumed());
				break;
			case Stage::Flush: CHECK(fault.hits == 1 && fault.detachAttempts == 2); break;
			default: CHECK(fault.hits == 3); break;
			}
		}

		/** @brief Verify terminal state, mount cleanup and temporary-directory removal. */
		void failWindowsWrite(const fs::path& iso, const fs::path& device, Stage stage) {
			const auto before = readFile("/proc/self/mountinfo");
			Fault fault{stage, {}, 0, {}, {}, {}};
			std::vector<ProgressInfo> progress;
			auto& row = progress.emplace_back(iso.filename().string(), device.string(), "test", iso.string());
			row.verifyRequested = true;
			row.bufferedWrites = true;
			GlobalState::g_operationCancelled = false;
			{
				Scope scope(fault.plan);
				struct Reset {
					~Reset() {
						activeFault = nullptr;
						GlobalState::g_operationCancelled = false;
					}
				} reset;
				activeFault = &fault;
				CHECK(!writeIsoToDevice(iso.string(), device.string(), 0, progress));
			}
			checkInjection(fault);
			const bool cancelled = stage == Stage::CancelCopy || stage == Stage::CancelVerify;
			const bool verifying = stage == Stage::Corrupt || stage == Stage::CancelVerify;
			CHECK(!row.completed && row.failed != cancelled && row.cancelObserved == cancelled);
			CHECK(row.writeCompleted == verifying && row.verifying == verifying);
			CHECK_EQ(readFile("/proc/self/mountinfo"), before);
			for (const auto& path : {fault.fat, fault.ntfs, fault.iso}) {
				CHECK(path.empty() || !fs::exists(path));
			}
		}
	} // namespace

	/** @brief Each failure reuses the same device, followed by a clean write and independent byte comparison. */
	void windowsFaults(const fs::path& iso, const fs::path& device) {
		for (auto stage : {Stage::Partition, Stage::FormatFat, Stage::FormatNtfs, Stage::MountNtfs,
			Stage::Copy, Stage::Flush, Stage::CancelCopy, Stage::Corrupt, Stage::CancelVerify}) {
			if ((stage == Stage::Corrupt || stage == Stage::CancelVerify) && !usb_verify::checksumSupported()) {
				std::cout << "SKIP: Windows readback fault " << static_cast<int>(stage) << " requires hardware checksum support\n";
				continue;
			}
			try {
				failWindowsWrite(iso, device, stage);
			} catch (const std::exception& e) {
				throw std::runtime_error(std::format("Windows fault stage {}: {}", static_cast<int>(stage), e.what()));
			}
		}
	}
} // namespace isocmd_tests
