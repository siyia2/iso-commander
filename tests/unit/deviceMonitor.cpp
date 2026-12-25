// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file deviceMonitor.cpp
 * @brief Synthetic kernel messages and deterministic mapping refresh deadlines.
 */

#include "../common/testHarness.h"

import isocmd.frontend.tui.write2usb.monitor;

namespace isocmd_tests {
	using WriteDeviceMonitor::Monitor;
	using WriteDeviceMonitor::RefreshSchedule;
	using Action = RefreshSchedule::Action;
	using namespace std::chrono_literals;

	/** @brief Exercise USB block notification filtering without live devices. */
	static void deviceMonitorEvents() {
		const auto matches = [](const char* data, std::size_t size) {
			return Monitor::blockEvent(data, size);
		};
		constexpr char add[] = "ACTION=add\0SUBSYSTEM=block\0DEVPATH=/devices/pci/usb12/12-1/block/sdc";
		constexpr char remove[] = "DEVPATH=/devices/pci/usb2/2-1/block/sdc\0ACTION=remove\0SUBSYSTEM=block";
		constexpr char change[] = "SUBSYSTEM=block\0ACTION=change\0DEVPATH=/devices/pci/usb2/2-1/block/sdc/sdc1";
		constexpr char sata[] = "ACTION=change\0SUBSYSTEM=block\0DEVPATH=/devices/pci/ata1/block/sda";
		constexpr char fake[] = "ACTION=add\0SUBSYSTEM=block\0DEVPATH=/devices/usb_storage/block/sda";
		constexpr char other[] = "ACTION=bind\0SUBSYSTEM=block\0DEVPATH=/devices/usb2/block/sdc";
		constexpr char subsystem[] = "ACTION=add\0SUBSYSTEM=usb\0DEVPATH=/devices/usb2/2-1";
		CHECK(matches(add, sizeof(add)));
		CHECK(matches(remove, sizeof(remove)));
		CHECK(matches(change, sizeof(change)));
		CHECK(!matches(sata, sizeof(sata)));
		CHECK(!matches(fake, sizeof(fake)));
		CHECK(!matches(other, sizeof(other)));
		CHECK(!matches(subsystem, sizeof(subsystem)));
		CHECK(!matches(add, sizeof(add) - 1));
	}

	/** @brief Check complete, missing and truncated fields, including a kernel header. */
	static void eventBoundaries() {
		constexpr char message[] = "add@/devices/usb1/1-2/block/sdb\0DEVNAME=sdb\0"
			"SUBSYSTEM=block\0DEVPATH=/devices/usb1/1-2/block/sdb\0ACTION=add";
		CHECK(Monitor::blockEvent(message, sizeof(message)));
		for (std::size_t n = 0; n < sizeof(message); ++n) {
			CHECK(!Monitor::blockEvent(message, n));
		}
		using namespace std::string_view_literals;
		for (auto event : {"\0"sv, "SUBSYSTEM=block\0DEVPATH=/usb1/x\0"sv,
			"ACTION=add\0DEVPATH=/usb1/x\0"sv, "ACTION=add\0SUBSYSTEM=block\0"sv,
			"ACTION=add\0SUBSYSTEM=block\0DEVPATH=/usb1/x\0BROKEN"sv,
			"ACTION=added\0SUBSYSTEM=block\0DEVPATH=/usb1/x\0"sv,
			"ACTION=change\0SUBSYSTEM=blockx\0DEVPATH=/usb1/x\0"sv}) {
			CHECK(!Monitor::blockEvent(event.data(), event.size()));
		}
	}

	/** @brief Only complete numeric USB bus components identify a USB ancestor. */
	static void busPaths() {
		using namespace std::string_literals;
		const auto matches = [](const char* path) {
			const auto data = "ACTION=change\0SUBSYSTEM=block\0DEVPATH=/devices/"s + path;
			return Monitor::blockEvent(data.c_str(), data.size() + 1);
		};
		for (auto path : {"pci/nvme/nvme0/block/nvme0n1", "virtual/block/loop0", "usb/block/sda",
			"usb1x/block/sda", "usb-2/block/sda", "usb12", "notusb1/block/sda", "USB3/block/sda"}) {
			CHECK(!matches(path));
		}
		CHECK(matches("pci/usb_controller/usb123/123-1/host0/block/sda/sda1"));
	}

	/** @brief Ensure status-only updates never defer the one-second reconciliation. */
	static void refreshDeadlines() {
		constexpr std::chrono::steady_clock::time_point start{};
		RefreshSchedule schedule(start, true);
		CHECK(schedule.tick(start + 299ms, {}, true, true) == Action::None);
		CHECK(schedule.tick(start + 300ms, {}, true, true) == Action::Status);
		CHECK(schedule.tick(start + 400ms, {.mounts = true}, true, true) == Action::Status);
		CHECK(schedule.tick(start + 699ms, {}, true, true) == Action::None);
		CHECK(schedule.tick(start + 700ms, {}, true, true) == Action::Status);
		CHECK(schedule.tick(start + 999ms, {}, true, true) == Action::None);
		CHECK(schedule.tick(start + 1000ms, {}, true, true) == Action::Discover);
		CHECK(schedule.tick(start + 1100ms, {}, true, true) == Action::None);
		CHECK(schedule.tick(start + 1300ms, {}, true, true) == Action::Status);
		CHECK(schedule.tick(start + 2000ms, {}, true, false) == Action::Discover);
	}

	/** @brief Device events restart discovery and take priority over simultaneous mount changes. */
	static void eventDeadlines() {
		constexpr std::chrono::steady_clock::time_point start{};
		RefreshSchedule schedule(start, true);
		CHECK(schedule.tick(start + 100ms, {.devices = true}, true, false) == Action::Discover);
		CHECK(schedule.tick(start + 200ms, {.devices = true, .mounts = true}, true, true) == Action::Discover);
		CHECK(schedule.tick(start + 500ms, {.mounts = true}, true, false) == Action::None);
		CHECK(schedule.tick(start + 1000ms, {}, true, false) == Action::None);
		CHECK(schedule.tick(start + 1200ms, {}, true, false) == Action::Discover);
		CHECK(schedule.tick(start + 1300ms, {.devices = true}, false, true) == Action::Discover);
		CHECK(schedule.tick(start + 1599ms, {}, false, true) == Action::None);
		CHECK(schedule.tick(start + 1600ms, {}, false, true) == Action::Discover);
		RefreshSchedule fallback(start, false);
		CHECK(fallback.tick(start + 299ms, {}, false, false) == Action::None);
		CHECK(fallback.tick(start + 300ms, {}, false, false) == Action::Discover);
		CHECK(fallback.tick(start + 600ms, {.mounts = true}, false, true) == Action::Discover);
	}

	/** @brief Run parser and refresh policy regressions without wall-clock sleeps. */
	void deviceMonitor() {
		deviceMonitorEvents();
		eventBoundaries();
		busPaths();
		refreshDeadlines();
		eventDeadlines();
	}
} // namespace isocmd_tests
