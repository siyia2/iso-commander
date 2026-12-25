// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file deviceDiscovery.cpp
 * @brief Checks USB discovery and mount classification with synthetic system roots.
 */

#include "../common/testHarness.h"

import isocmd.write2usb.device.discovery;
import isocmd.write2usb.device.monitor;

namespace isocmd_tests {
	/** @brief Exercise USB block notification filtering without live devices. */
	static void deviceMonitorEvents() {
		using WriteDeviceMonitor::Monitor;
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

	/**
	 * @brief Exercise USB discovery and mount classification.
	 */
	void deviceDiscovery() {
		deviceMonitorEvents();
		TempDir tmp;
		const DeviceDiscoveryPaths paths{tmp.path/"sys/block", tmp.path/"dev", tmp.path/"mounts"};
		fs::create_directories(paths.sysBlock);
		fs::create_directories(paths.dev/"disk/by-id");
		auto device = [&](const std::string& name, const std::string& removable, bool usb) {
			const auto parent = tmp.path/"devices"/name;
			const auto node = parent/"block"/name;
			fs::create_directories(node/"device");
			if (usb) {
				writeFile(parent/"idVendor", "1234\n");
			}
			writeFile(node/"removable", removable);
			writeFile(node/"device/model", "  Test Drive \t\n");
			fs::create_directory_symlink(node, paths.sysBlock/name);
			writeFile(paths.dev/name, ""); // synthetic nodes, never opened for writing by discovery
		};
		device("sda", "1\n", true); device("sdb", "0\n", true);
		device("sdc", "1\n", false); device("sdd", "bad\n", true);
		device("loop0", "1\n", true); device("ramdisk", "1\n", true);
		device("zram0", "1\n", true); device("sda1", "1\n", true);
		device("sde", "1\n", true); fs::remove(paths.dev/"sde");
		const auto a = (paths.dev/"sda").string();
		const auto alias = paths.dev/"disk/by-id/usb-test";
		fs::create_symlink(paths.dev/"sda", alias);
		CHECK(isRemovableUsbDevice(a, paths) && isRemovableUsbDevice(alias.string(), paths));
		for (const auto* name : {"sdb", "sdc", "sdd", "sde", "missing"}) {
			CHECK(!isRemovableUsbDevice((paths.dev/name).string(), paths));
		}
		CHECK(!isRemovableUsbDevice("/outside/sda", paths));
		CHECK(getDriveName(a, paths) == "Test Drive");
		writeFile(paths.sysBlock / "sda" / "size", "4096\n");
		CHECK(getBlockDeviceSize(a, paths) == 4096ULL * 512);
		CHECK(getBlockDeviceSize((paths.dev / "missing").string(), paths) == 0);
		CHECK(getDriveName((paths.dev/"missing").string(), paths) == "Unknown Drive");
		CHECK(getRemovableUsbDevices(paths) == std::vector<std::string>{a});
		// A malformed removable attribute must not pass the discovery fast path.
		writeFile(paths.sysBlock/"sdd"/"removable", "1 junk\n");
		CHECK(getRemovableUsbDevices(paths) == std::vector<std::string>{a});
		// An unexpected device alias must still validate its resolved target.
		fs::remove(paths.dev/"sda");
		fs::create_symlink(paths.dev/"sdb", paths.dev/"sda");
		CHECK(getRemovableUsbDevices(paths).empty());
		fs::remove(paths.dev/"sda");
		writeFile(paths.dev/"sda", "");
		const std::vector<std::string> discovered{a};
		const auto diskseq = paths.sysBlock / "sda" / "diskseq";
		const auto unavailable = captureDeviceIdentities(discovered, paths);
		CHECK(unavailable.size() == 1 && unavailable.front().first == a);
		CHECK(!unavailable.front().second);
		writeFile(diskseq, "42\n");
		const auto original = captureDeviceIdentities(discovered, paths);
		CHECK(original.front().second == 42);
		CHECK(captureDeviceIdentities(discovered, paths) == original);
		writeFile(diskseq, "43\n");
		CHECK(captureDeviceIdentities(discovered, paths) != original);
		CHECK(getRemovableUsbDevices(paths) == discovered);
		for (const auto* invalid : {"-1\n", "42junk\n", "18446744073709551616\n", "\n"}) {
			writeFile(diskseq, invalid);
			CHECK(captureDeviceIdentities(discovered, paths) == unavailable);
		}
		fs::remove(diskseq);
		CHECK(captureDeviceIdentities(discovered, paths) == unavailable);

		writeFile(paths.mounts, "\n \t\n\t"+a+"1\t/mnt/test ext4 rw 0 0\n"+(paths.dev/"sdbx").string()+" /other ext4 rw 0 0\n");
		CHECK(isDeviceMounted(a, paths));
		CHECK(!isDeviceMounted((paths.dev/"sdb").string(), paths));
		const auto mountSources = readMountSources(paths);
		CHECK(mountSources == std::vector<std::string>{a+"1", (paths.dev/"sdbx").string()});
		CHECK(isDeviceMounted(a, paths, mountSources));
		CHECK(!isDeviceMounted((paths.dev/"sdb").string(), paths, mountSources));
		writeFile(paths.mounts, a+" /mnt/test ext4 rw 0 0\n");
		CHECK(isDeviceMounted(a, paths));
		fs::remove(paths.mounts); CHECK(!isDeviceMounted(a, paths));
		CHECK(isDeviceMounted(a, paths, mountSources));
		CHECK(readMountSources(paths).empty());
	}
} // namespace isocmd_tests
