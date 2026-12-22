// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file deviceDiscovery.cppm
 * @brief USB device discovery and device metadata queries.
 */

export module isocmd.write2usb.device.deviceDiscovery;

import std;

export {
	/**
	 * @brief Returns true if the block device or any of its partitions is currently mounted.
	 */
	bool isDeviceMounted(const std::string&);

	/**
	 * @brief Returns the drive's model name from sysfs, or "Unknown Drive" if unavailable.
	 */
	std::string getDriveName(const std::string&);

	/** @brief Select filesystem roots for live discovery or read-only test fixtures. */
	struct DeviceDiscoveryPaths {
		std::filesystem::path sysBlock = "/sys/block";
		std::filesystem::path dev = "/dev";
		std::filesystem::path mounts = "/proc/mounts";
	};

	/**
	 * @brief Read the display name for a block device.
	 */
	std::string getDriveName(const std::string&, const DeviceDiscoveryPaths&);

	/** @brief Device node and optional kernel disk generation, for refresh comparisons. */
	using DeviceIdentity = std::pair<std::string, std::optional<std::uint64_t>>;

	/**
	 * @brief Capture identities for already-discovered device nodes without opening disks.
	 * @return Path and disk sequence pairs; unavailable or invalid sequences are nullopt.
	 */
	std::vector<DeviceIdentity> captureDeviceIdentities(
		const std::vector<std::string>& devices, const DeviceDiscoveryPaths& paths = {});

	/**
	 * @brief Check whether the candidate is an eligible removable USB device.
	 */
	bool isRemovableUsbDevice(const std::string&, const DeviceDiscoveryPaths&);

	/**
	 * @brief Enumerate removable USB targets from the configured device discovery paths.
	 */
	std::vector<std::string> getRemovableUsbDevices(const DeviceDiscoveryPaths&);

	/**
	 * @brief Check whether the device or any of its partitions is mounted.
	 */
	bool isDeviceMounted(const std::string&, const DeviceDiscoveryPaths&);

	/** @brief Read mount sources once for a single validation batch. */
	std::vector<std::string> readMountSources(const DeviceDiscoveryPaths& paths = {});

	/** @brief Check a device against a previously read mount table. */
	bool isDeviceMounted(const std::string&, const DeviceDiscoveryPaths&,
		const std::vector<std::string>& mountSources);

	// --- Device discovery, validation and mapping APIs ---

	/**
	 * @brief Enumerates removable USB block devices visible to the system (deviceDiscovery.cpp).
	 */
	std::vector<std::string> getRemovableUsbDevices();

	/**
	 * @brief Queries the kernel for the total capacity of a block device.
	 *
	 * @param device Path to the device (e.g., "/dev/sdb").
	 * @return Size in bytes, or 0 if the sysfs size cannot be read.
	 */
	std::uint64_t getBlockDeviceSize(const std::string& device);

	/**
	 * @brief Read the device capacity in bytes, returning zero if unavailable.
	 */
	std::uint64_t getBlockDeviceSize(const std::string& device, const DeviceDiscoveryPaths& paths);


}
