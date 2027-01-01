// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file pairValidation.cppm
 * @brief Validation of image and destination device pairs.
 */

export module isocmd.backend.write2usb.device.pairValidation;

import std;
import isocmd.backend.write2usb.state.task;
import isocmd.backend.write2usb.device.discovery;

export {
	/** @brief Semantic failures from mapping parsing and USB pair validation. */
	enum class UsbValidationError {
		RootRequired, MappingsChanged, IdentityChanged, NotRemovable, Draining, Mounted, Busy,
		SizeUnavailable, CapacityExceeded, InvalidPair, InvalidIndex,
		IndexOutOfRange, InvalidDevicePath, DeviceNotFound, DuplicateDevice, MissingMapping
	};

	/** @brief Owned diagnostic data for deferred USB validation rendering. */
	struct UsbValidationRecord {
		UsbValidationError error;
		std::string value;
		std::string isoFilename;
		std::string driveName;
		std::uint64_t isoSize = 0;
		std::uint64_t deviceSize = 0;
	};

	/**
	 * @brief Check live mappings and collect diagnostics for rejected pairs.
	 * @return All passing pairs, or an empty list when permissions are missing.
	 */
	std::vector<std::pair<IsoInfo, std::string>> validateDevices(
		const std::vector<std::pair<std::size_t, std::string>>& deviceMap,
		const std::vector<IsoInfo>& selectedIsos,
		bool noPermissions,
		std::vector<UsbValidationRecord>& validationErrors);

	/**
	 * @brief Recheck the confirmed batch against one mount snapshot.
	 *
	 * Match freshly confirmed capacities by device path. A changed mapping
	 * or failed check records an error and discards all pairs for this batch.
	 * @pre ISO indices are one-based and within the selected list.
	 */
	std::vector<std::pair<IsoInfo, std::string>> validateConfirmedDevices(
		const std::vector<std::pair<std::size_t, std::string>>& deviceMap,
		const std::vector<IsoInfo>& selectedIsos, bool noPermissions,
		std::vector<UsbValidationRecord>& validationErrors,
		const std::vector<std::pair<std::string, std::uint64_t>>& confirmedSizes);

	/**
	 * @brief Parses semicolon-delimited INDEX>DEVICE mappings (pairValidation.cpp).
	 */
	std::vector<std::pair<std::size_t, std::string>> parseDeviceMappings(
		const std::string& pairString,
		std::size_t isoCount, std::vector<UsbValidationRecord>& errors);

	/** @brief Device and capacity checks shared by the interactive and CLI USB writers. */
	namespace WriteValidation {
		/**
		 * @brief Returns true if the device has write I/O in flight.
		 */
		bool isDeviceBusy(const std::string& device, const DeviceDiscoveryPaths& paths = {});

		/**
		 * @brief Selection-list status; mounted takes priority over pending writes.
		 */
		std::string_view deviceStatusLabel(const std::string& device, const DeviceDiscoveryPaths& paths = {});

		/**
		 * @brief Same status, using a mount snapshot shared across several devices.
		 */
		std::string_view deviceStatusLabel(const std::string& device, const DeviceDiscoveryPaths& paths,
			const std::vector<std::string>& mountSources);

		/**
		 * @brief Runs the device-level checks, independent of which ISO is paired with it.
		 *
		 * Checks that the device is a removable USB block device, is not reserved by
		 * the drain manager, is not mounted, has no write I/O in flight, and has
		 * a determinable size. These checks apply in both interactive and CLI modes.
		 *
		 * @param device Path used for the checks (canonical /dev/sdX).
		 * @param shown  Path displayed in error messages (what the user typed).
		 * @param[out] size Device size in bytes; only valid when no error is returned.
		 * @param paths Filesystem roots for device discovery and validation.
		 * @return An error message for the first failed check, or std::nullopt if
		 *         the device is usable.
		 */
		std::optional<UsbValidationRecord> checkDevice(const std::string& device,
			const std::string& shown, std::uint64_t& size,
			const DeviceDiscoveryPaths& paths = {});

		/**
		 * @brief Checks that an ISO fits on a device.
		 *
		 * @param iso        ISO to be written.
		 * @param device     Device path, used for the message and the drive-name lookup.
		 * @param deviceSize Device capacity in bytes (as returned by checkDevice()).
		 * @return A structured capacity error including both sizes and the
		 *         drive name, or std::nullopt if the ISO fits.
		 */
		std::optional<UsbValidationRecord> checkCapacity(const IsoInfo& iso,
			const std::string& device, std::uint64_t deviceSize);
	} // namespace WriteValidation
}
