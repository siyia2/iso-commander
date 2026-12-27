// SPDX-License-Identifier: GPL-3.0-or-later

/** @file targetRaces.cpp
 * @brief Verify final target checks on a pinned disposable loop device.
 */

#include "../common/testHarness.h"

import isocmd.backend.write2usb.iso.writer;
import isocmd.backend.write2usb.state.task;

namespace isocmd_tests {
	namespace {
		/** @brief Exercise a real write attempt with a stale snapshot. */
		bool refused(const fs::path& iso, const std::string& device, TargetSnapshot target) {
			std::vector<ProgressInfo> rows;
			auto& row = rows.emplace_back(iso.filename().string(), device, "test", iso.string());
			row.target = target;
			return !writeIsoToDevice(iso.string(), device, 0, rows) &&
				row.failed && !row.writeCompleted && !row.completed && row.bytesWritten == 0;
		}

		/** @brief Keep a writer lock across the gap between exclusive wipe and formatting. */
		void competingWriter(const fs::path& iso, const std::string& device, TargetSnapshot target) {
			const auto fd = posix::open(device.c_str(), posix::kO_RDWR | posix::kO_CLOEXEC);
			CHECK(fd >= 0);
			posix::FileLock lock{};
			lock.l_type = posix::kF_WRLCK;
			lock.l_whence = posix::kSEEK_SET;
			const bool locked = posix::fcntl(fd, posix::kF_OFD_SETLK, &lock) == 0;
			const auto child = locked ? posix::fork() : -1;
			if (child == 0) {
				posix::close(fd);
				posix::_exit(refused(iso, device, target) ? 0 : 1);
			}
			int status = 0;
			const bool waited = child > 0 && posix::waitpid(child, &status, 0) == child;
			posix::close(fd);
			CHECK(waited && posix::exited(status) && posix::exitStatus(status) == 0);
		}
	} // namespace

	/** @brief Model disappearance, stale size and same-path reuse without disconnecting hardware. */
	TargetSnapshot targetRaces(const fs::path& iso, const std::string& device, int pinned) {
		TargetSnapshot target;
		target.capacity = target.check(pinned);
		CHECK(target.capacity > 0);
		std::string before(65536, '\0'), after = before;
		CHECK(posix::pread(pinned, before.data(), before.size(), 0) == 65536);
		TempDir tmp;
		const auto alias = tmp.path / "device";
		fs::create_symlink(device, alias);
		CHECK(fs::remove(alias));
		CHECK(refused(iso, alias.string(), target));
		CHECK(refused(iso, device, {target.capacity + 512, {}}));
		std::uint64_t sequence = 0;
		if (posix::ioctl(pinned, posix::kBLKGETDISKSEQ, &sequence) == 0) {
			target.sequence = sequence;
			CHECK(refused(iso, device, {target.capacity, sequence + 1}));
		} else {
			std::cout << "SKIP: loop disk sequence unavailable\n";
		}
		competingWriter(iso, device, target);
		CHECK(posix::pread(pinned, after.data(), after.size(), 0) == 65536);
		CHECK(before == after);
		return target;
	}
} // namespace isocmd_tests
