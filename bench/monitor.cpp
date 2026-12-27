// SPDX-License-Identifier: GPL-3.0-or-later

/** @file monitor.cpp
 * @brief Measure the mapping prompt's monitor and discovery routines with isolated inputs.
 */

/** Reuse the integration adapter and its local datagram fixture. */
#include "tests/integration/deviceMonitor.cpp"
import isocmd.backend.write2usb.device.discovery;

namespace {
	using Clock = std::chrono::steady_clock;
	using Schedule = WriteDeviceMonitor::RefreshSchedule;
	using Action = Schedule::Action;
	using namespace std::string_view_literals;
	constexpr auto added = "ACTION=add\0SUBSYSTEM=block\0DEVPATH=/devices/usb1/1-1/block/sda\0"sv;
	constexpr auto removed = "ACTION=remove\0SUBSYSTEM=block\0DEVPATH=/devices/usb1/1-1/block/sda\0"sv;
	constexpr auto changed = "ACTION=change\0SUBSYSTEM=block\0DEVPATH=/devices/usb1/1-1/block/sda\0"sv;
	constexpr auto unrelated = "ACTION=change\0SUBSYSTEM=block\0DEVPATH=/devices/virtual/block/loop0\0"sv;

	/** @brief Report elapsed picoseconds per operation, excluding fixture setup. */
	void report(std::string_view name, Clock::duration elapsed, int count) {
		std::cout << name << ' ' << std::chrono::duration_cast<std::chrono::duration<long long, std::pico>>(elapsed).count() / count << '\n';
	}

	/** @brief Check one simulated minute of 100 ms editor ticks without sleeping. */
	void cadence(bool available) {
		Fixture f;
		f.denySocket = !available;
		Monitor monitor(true);
		CHECK(monitor.active() == available);
		Schedule schedule({}, available);
		int scans = 0, statuses = 0;
		for (int i = 1; i <= 600; ++i) {
			const auto now = Clock::time_point{} + std::chrono::milliseconds(100 * i);
			const auto action = schedule.tick(now, monitor.changes(), monitor.active(), true);
			scans += action == Action::Discover;
			statuses += action == Action::Status;
		}
		CHECK(scans == (available ? 60 : 200));
		CHECK(statuses == (available ? 180 : 0));
		CHECK(f.polls == 600 && f.receives == 0);
	}

	/** @brief Measure idle polls and injected mount readiness without discovery. */
	void polling(bool mounts) {
		Fixture f;
		Monitor monitor(true);
		CHECK(monitor.active());
		constexpr int count = 30000;
		Schedule schedule({}, true);
		int hits = 0;
		const auto start = Clock::now();
		for (int i = 0; i < count; ++i) {
			f.mountEvents = mounts ? posix::kPOLLPRI : 0;
			const auto action = schedule.tick({}, monitor.changes(), monitor.active(), true);
			hits += action == (mounts ? Action::Status : Action::None);
		}
		const auto elapsed = Clock::now() - start;
		CHECK(hits == count && f.polls == count && f.receives == 0 && monitor.active());
		report(mounts ? "mount_status" : "idle_poll", elapsed, count);
	}

	/** @brief Time only the receiving side of each prequeued batch. */
	void notifications(std::string_view name, int width, bool relevant) {
		Fixture f;
		Monitor monitor(true);
		CHECK(monitor.active());
		Schedule schedule({}, true);
		const int count = width == 1 ? 6000 : 300;
		constexpr std::string_view events[] = {added, removed, changed};
		Clock::duration elapsed{};
		for (int i = 0; i < count; ++i) {
			for (int j = 0; j < width; ++j) {
				f.send(relevant && j % 4 == 0 ? events[(i + j) % 3] : unrelated);
			}
			const auto start = Clock::now();
			const auto action = schedule.tick({}, monitor.changes(), monitor.active(), true);
			elapsed += Clock::now() - start;
			CHECK(action == (relevant ? Action::Discover : Action::None));
		}
		CHECK(f.receives == count * (width == 64 ? 64 : width + 1));
		CHECK(monitor.active() && !monitor.changes().devices);
		report(name, elapsed, count);
	}

	/** @brief Create only ordinary files in a private mock device tree. */
	void populate(const DeviceDiscoveryPaths& paths, int count) {
		namespace fs = std::filesystem;
		fs::create_directories(paths.dev);
		fs::create_directories(paths.sysBlock);
		std::ofstream mounts(paths.mounts);
		for (int i = 0; i < 128; ++i) {
			mounts << "tmpfs /scratch/" << i << " tmpfs rw 0 0\n";
		}
		for (int i = 0; i < count; ++i) {
			std::string name = i < 26 ? "sd" : "sda";
			name += char('a' + i % 26);
			const auto disk = paths.sysBlock / name;
			fs::create_directory(disk);
			std::ofstream(paths.dev / name).put('x');
			std::ofstream(disk / "idVendor") << "1234\n";
			std::ofstream(disk / "removable") << "1\n";
			std::ofstream(disk / "diskseq") << i + 1 << '\n';
			if (i % 2 == 0) {
				mounts << (paths.dev / name).string() << "1 /media/" << i << " vfat rw 0 0\n";
			}
		}
		CHECK(mounts.good());
	}

	/** @brief Measure stable discovery and the shared mount snapshot separately. */
	void discovery(int count) {
		isocmd_tests::TempDir tmp;
		const DeviceDiscoveryPaths paths{tmp.path / "block", tmp.path / "dev", tmp.path / "mounts"};
		populate(paths, count);
		const auto devices = getRemovableUsbDevices(paths);
		CHECK(int(devices.size()) == count);
		const auto expected = captureDeviceIdentities(devices, paths);
		CHECK(std::ranges::all_of(expected, [](const auto& id) { return id.second.has_value(); }));
		const int rounds = count == 32 ? 32 : 256;
		const auto start = Clock::now();
		for (int i = 0; i < rounds; ++i) {
			const auto current = captureDeviceIdentities(getRemovableUsbDevices(paths), paths);
			CHECK(std::ranges::is_permutation(current, expected));
		}
		report("discover_" + std::to_string(count), Clock::now() - start, rounds);
		if (count == 32) {
			const auto begin = Clock::now();
			for (int i = 0; i < 256; ++i) {
				const auto sources = readMountSources(paths);
				CHECK(sources.size() == 144);
				CHECK(std::ranges::count_if(devices, [&](const auto& dev) {
					return isDeviceMounted(dev, paths, sources);
				}) == 16);
			}
			report("mount_snapshot_32", Clock::now() - begin, 256);
		}
	}
} // namespace

/** @brief Verify the scheduling contract before collecting performance samples. */
int main() {
	cadence(true);
	cadence(false);
	polling(false);
	polling(true);
	notifications("usb_event", 1, true);
	notifications("ignored_event", 1, false);
	notifications("mixed_burst_64", 64, true);
	for (int count : {0, 1, 32}) {
		discovery(count);
	}
}
