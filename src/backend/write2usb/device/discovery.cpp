// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file discovery.cpp
 * @brief Removable USB device discovery and metadata collection.
 */

/**
 * Finds removable USB block devices and checks their properties through Linux sysfs.
 */

module isocmd.backend.write2usb.device.discovery;

import std;


namespace fs = std::filesystem;

/**
 * Device discovery (sysfs / procfs)
 */

/**
 * @brief Reads a block device's model name from sysfs.
 *
 * Reads /sys/block/DEVICE/device/model and trims surrounding whitespace.
 *
 * @param paths Filesystem locations used to query device metadata.
 * @param device Absolute block-device path (e.g. /dev/sdc).
 * @return Model name, or "Unknown Drive" if the file is absent or empty.
 */
std::string getDriveName(const std::string& device, const DeviceDiscoveryPaths& paths) {
	std::string deviceName = device.substr(device.find_last_of('/') + 1);
	const auto sysfsPath = paths.sysBlock / deviceName / "device/model";

	std::ifstream modelFile(sysfsPath);
	std::string driveName;

	if (modelFile.is_open()) {
		std::getline(modelFile, driveName);
		driveName.erase(0, driveName.find_first_not_of(" \t"));
		driveName.erase(driveName.find_last_not_of(" \t") + 1);
	}

	return driveName.empty() ? "Unknown Drive" : driveName;
}

namespace {
	/** @brief Borrow the first whitespace-delimited field of a mount-table line. */
	static std::string_view mountSource(std::string_view line) {
		constexpr std::string_view whitespace = " \t\r\n\v\f";
		const auto first = line.find_first_not_of(whitespace);
		if (first == std::string_view::npos) {
			return {};
		}
		line.remove_prefix(first);
		return line.substr(0, line.find_first_of(whitespace));
	}

	/** @brief Strip the configured device directory from a node or mount source. */
	static std::string_view deviceNameWithoutPrefix(std::string_view name, std::string_view prefix) {
		return name.starts_with(prefix) ? name.substr(prefix.size()) : name;
	}

	/** @brief Match an exact disk name or a partition with a numeric suffix. */
	static bool matchesMountSource(std::string_view source, std::string_view deviceName, std::string_view prefix) {
		source = deviceNameWithoutPrefix(source, prefix);
		return source == deviceName || (source.starts_with(deviceName) &&
			std::isdigit(static_cast<unsigned char>(source[deviceName.size()])));
	}

	/**
	 * @brief Reads and right-trims the first line of a sysfs attribute file.
	 *
	 * @param attributePath Full path to the sysfs attribute file to read.
	 * @return Trimmed string contents of the first line, or std::nullopt on read failure.
	 */
	static std::optional<std::string> readTrimmedSysfsAttribute(const fs::path& attributePath) {
		std::ifstream file(attributePath);
		std::string value;
		if (!file || !std::getline(file, value)) {
			return std::nullopt;
		}

		while (!value.empty() &&
			std::isspace(static_cast<unsigned char>(value.back()))) {
			value.pop_back();
		}

		return value;
	}

	/**
	 * @brief Walks up a canonical sysfs path looking for a USB device node.
	 *
	 * Identifies a USB device ancestor by checking for the presence of an
	 * "idVendor" file at each directory level up to the root path.
	 *
	 * @param canonicalSysPath Canonical path within the sysfs hierarchy.
	 * @param ec Working error code cleared across filesystem probes.
	 * @return true if an ancestor directory contains "idVendor", false otherwise.
	 */
	static bool hasUsbVendorAncestor(const fs::path& canonicalSysPath, std::error_code& ec) {
		for (fs::path p = canonicalSysPath; p != p.root_path(); p = p.parent_path()) {
			if (fs::exists(p / "idVendor", ec)) {
				return true;
			}
			ec.clear();
		}

		return false;
	}

	/** @brief True only for whole disk names of the form sdX (sda, sdc, sdaa). */
	static bool isSdDiskName(std::string_view name) {
		return name.size() > 2 && name.starts_with("sd") &&
			std::ranges::all_of(name.substr(2), [](char c) { return c >= 'a' && c <= 'z'; });
	}

	/**
	 * @brief The single definition of an eligible drive, cheapest checks first.
	 *
	 * @param name Kernel disk name (e.g. sdc).
	 * @param paths Filesystem locations used to query device metadata.
	 * @return true if the disk is named sdX, removable and USB-attached.
	 */
	static bool isRemovableUsbDisk(const std::string& name, const DeviceDiscoveryPaths& paths) {
		if (!isSdDiskName(name)) {
			return false;
		}

		const fs::path sysPath = paths.sysBlock / name;
		const auto removable = readTrimmedSysfsAttribute(sysPath / "removable");
		if (!removable || *removable != "1") {
			return false;
		}

		std::error_code ec;
		const auto resolved = fs::canonical(sysPath, ec);
		return !ec && hasUsbVendorAncestor(resolved, ec);
	}
} // namespace

/**
 * @brief Read disk generation numbers for discovered device nodes from sysfs.
 *
 * Missing or malformed attributes fall back to path-only identity, including on
 * older kernels. A changed generation invalidates cached display metadata.
 * @param devices Discovered device node paths (not aliases).
 * @param paths Filesystem roots for live discovery or fixtures.
 * @return Identities in the same order as the supplied paths.
 */
std::vector<DeviceIdentity> captureDeviceIdentities(
	const std::vector<std::string>& devices, const DeviceDiscoveryPaths& paths) {
	std::vector<DeviceIdentity> identities;
	identities.reserve(devices.size());
	for (const auto& device : devices) {
		std::optional<std::uint64_t> sequence;
		const auto name = fs::path(device).filename();
		if (const auto value = readTrimmedSysfsAttribute(paths.sysBlock / name / "diskseq")) {
			std::uint64_t number = 0;
			const auto end = value->data() + value->size();
			const auto result = std::from_chars(value->data(), end, number);
			if (result.ec == std::errc{} && result.ptr == end) {
				sequence = number;
			}
		}
		identities.emplace_back(device, sequence);
	}
	return identities;
}

/**
 * @brief Returns true if @p devicePath is a removable USB block device.
 *
 * Resolves symlinks (e.g. /dev/disk/by-id/...), requires the target to be a
 * whole sdX disk whose sysfs "removable" attribute reads "1", and confirms USB
 * ancestry. Fails closed on any error.
 *
 * @param devicePath Block-device path (must start with /dev/).
 * @param paths Filesystem locations used to query device metadata.
 * @return true if the device is a removable USB block device.
 */
bool isRemovableUsbDevice(const std::string& devicePath, const DeviceDiscoveryPaths& paths) {
	try {
		if (!devicePath.starts_with(paths.dev.string() + "/")) {
			return false;
		}

		std::error_code ec;
		const auto node = fs::canonical(devicePath, ec);
		if (ec) {
			return false;
		}

		return isRemovableUsbDisk(node.filename().string(), paths);
	} catch (...) {
		return false;
	}
}

/**
 * @brief Enumerates removable USB block devices visible in /sys/block.
 *
 * Ordinary nodes use their kernel name directly. Aliases require target resolution.
 *
 * @param paths Filesystem roots for device discovery.
 * @return Device paths under paths.dev (normally /dev).
 */
std::vector<std::string> getRemovableUsbDevices(const DeviceDiscoveryPaths& paths) {
	std::vector<std::string> devices;

	try {
		for (const auto& entry : fs::directory_iterator(paths.sysBlock)) {
			const auto name = entry.path().filename().string();
			if (!isSdDiskName(name)) {
				continue;
			}

			const auto devPath = paths.dev / name;
			std::error_code ec;
			const auto status = fs::symlink_status(devPath, ec);
			if (ec || !fs::exists(status)) {
				continue;
			}

			// Only aliases can change the kernel name used for sysfs checks.
			if (fs::is_symlink(status) ? isRemovableUsbDevice(devPath.string(), paths)
			                           : isRemovableUsbDisk(name, paths)) {
				devices.push_back(devPath.string());
			}
		}
	} catch (const fs::filesystem_error& e) {
		std::cerr << "Filesystem error: " << e.what() << '\n';
	}

	return devices;
}

/**
 * @brief Returns true if @p device or any of its partitions is mounted.
 *
 * Parses /proc/mounts and compares the base device name (without /dev/)
 * against each mounted entry, including partition nodes whose names start
 * with the same base and continue with a digit.
 *
 * @param device Absolute block-device path (e.g. /dev/sdb).
 * @param paths Filesystem roots for mount and device discovery.
 * @return true on a matching mount entry; false if none is found or the mount
 *         table cannot be opened.
 */
bool isDeviceMounted(const std::string& device, const DeviceDiscoveryPaths& paths) {
	std::ifstream mountsFile(paths.mounts);
	const auto prefix = paths.dev.string() + "/";
	const auto deviceName = deviceNameWithoutPrefix(device, prefix);
	std::string line;
	while (std::getline(mountsFile, line)) {
		const auto source = mountSource(line);
		if (!source.empty() && matchesMountSource(source, deviceName, prefix)) {
			return true;
		}
	}
	return false;
}

/** @brief Read the source column of the mount table for a single batch. */
std::vector<std::string> readMountSources(const DeviceDiscoveryPaths& paths) {
	std::ifstream mountsFile(paths.mounts);
	std::vector<std::string> sources;
	std::string line;
	while (std::getline(mountsFile, line)) {
		const auto source = mountSource(line);
		if (!source.empty()) {
			sources.emplace_back(source);
		}
	}
	return sources;
}

/** @brief Match whole disks and partition names against a mount snapshot. */
bool isDeviceMounted(const std::string& device, const DeviceDiscoveryPaths& paths,
	const std::vector<std::string>& mountSources) {
	const auto prefix = paths.dev.string() + "/";
	const auto deviceName = deviceNameWithoutPrefix(device, prefix);
	return std::ranges::any_of(mountSources, [&](std::string_view source) {
		return matchesMountSource(source, deviceName, prefix);
	});
}

/**
 * Production entry points retain their original system paths.
 */
/**
 * @brief Read the display name for a block device.
 */
std::string getDriveName(const std::string& device) { return getDriveName(device, {}); }

/**
 * @brief Check whether the candidate is an eligible removable USB device.
 */
bool isRemovableUsbDevice(const std::string& device) { return isRemovableUsbDevice(device, {}); }

/**
 * @brief Enumerate removable USB targets from the configured device discovery paths.
 */
std::vector<std::string> getRemovableUsbDevices() { return getRemovableUsbDevices({}); }

/**
 * @brief Check whether the device or any of its partitions is mounted.
 */
bool isDeviceMounted(const std::string& device) { return isDeviceMounted(device, {}); }

/**
 * @brief Queries the size of a block device in bytes.
 *
 * Reads @c /sys/block/DEVICE/size from sysfs, which reports the device
 * size in 512-byte units. This avoids opening the block device
 * directly, preventing thread blocking during active kernel I/O flushes.
 *
 * @param device Absolute path to the block device (e.g. @c /dev/sdb).
 * @param paths Filesystem roots (defaults used by the one-argument overload).
 * @return Size in bytes, or @c 0 on failure or if the sysfs entry is absent.
 */
std::uint64_t getBlockDeviceSize(const std::string& device, const DeviceDiscoveryPaths& paths) {
	std::string deviceName = device.substr(device.find_last_of('/') + 1);
	std::ifstream sizeFile(paths.sysBlock / deviceName / "size");

	std::uint64_t sectors = 0;
	if (!(sizeFile >> sectors)) {
		return 0;
	}

	// sysfs /size is always in 512-byte units regardless of
	// the drive's physical sector size
	return sectors * 512ULL;
}

/**
 * @brief Read the device capacity in bytes, returning zero if unavailable.
 */
std::uint64_t getBlockDeviceSize(const std::string& device) {
	return getBlockDeviceSize(device, {});
}
