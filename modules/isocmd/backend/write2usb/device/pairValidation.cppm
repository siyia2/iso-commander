// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file pairValidation.cppm
 * @brief Validation of image and destination device pairs.
 */

export module isocmd.backend.write2usb.device.pairValidation;

import std;
import isocmd.backend.display.themes;
import isocmd.backend.write2usb.state.task;
import isocmd.backend.write2usb.device.discovery;

export {
	/**
	 * @brief Validates parsed ISO-to-device mappings and returns viable pairs.
	 */
	std::vector<std::pair<IsoInfo, std::string>> validateDevices(
		const std::vector<std::pair<std::size_t, std::string>>& deviceMap,
		const std::vector<IsoInfo>& selectedIsos,
		bool noPermissions,
		std::vector<std::string>& validationErrors);

	/** @brief Repeat validation using capacities freshly checked after confirmation. */
	std::vector<std::pair<IsoInfo, std::string>> validateConfirmedDevices(
		const std::vector<std::pair<std::size_t, std::string>>& deviceMap,
		const std::vector<IsoInfo>& selectedIsos, bool noPermissions,
		std::vector<std::string>& validationErrors,
		const std::vector<std::pair<std::string, std::uint64_t>>& confirmedSizes);

	/**
	 * @brief Parses semicolon-delimited INDEX>DEVICE mappings (pairValidation.cpp).
	 */
	std::vector<std::pair<std::size_t, std::string>> parseDeviceMappings(
		const std::string& pairString,
		std::size_t isoCount, std::vector<std::string>& errors);

	/**
	 * Shared validation helpers (pairValidation.cpp)
	 */

	/**
	 * @brief Shared validation helpers used by the interactive write2usb UI and
	 *
	 * @namespace WriteValidation
	 *        the non-interactive CLI writer.
	 *
	 * Defined in pairValidation.cpp alongside validateDevices().
	 */
	namespace WriteValidation {
		/**
		 * @brief Builds a themed error message that has no associated path.
		 *
		 * @param wt  Active write theme supplying the label and reset colours.
		 * @param msg Message text (e.g. "Root privileges are required").
		 * @return The message prefixed with the error label colour and terminated
		 *         with a colour reset.
		 */
		std::string plainErr(const UI::WriteTheme& wt, const std::string& msg);

		/**
		 * @brief Builds a themed error message of the form "'<path>' <message>".
		 *
		 * @param wt   Active write theme.
		 * @param path Path to display, quoted, at the start of the message.
		 * @param msg  Message text; include a leading space (e.g. " is not an ISO file").
		 * @return The fully coloured message string.
		 */
		std::string pathErr(const UI::WriteTheme& wt, const std::string& path, const std::string& msg);

		/**
		 * @brief Prints a themed "Validation errors:" block to stderr.
		 *
		 * @param wt   Active write theme.
		 * @param errs Pre-formatted error messages, printed as indented bullets.
		 */
		void printValidationErrors(const UI::WriteTheme& wt, const std::vector<std::string>& errs);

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
		 * @param wt     Active write theme.
		 * @param device Path used for the checks (canonical /dev/sdX).
		 * @param shown  Path displayed in error messages (what the user typed).
		 * @param[out] size Device size in bytes; only valid when no error is returned.
		 * @param paths Filesystem roots for device discovery and validation.
		 * @return An error message for the first failed check, or std::nullopt if
		 *         the device is usable.
		 */
		std::optional<std::string> checkDevice(const UI::WriteTheme& wt, const std::string& device,
			const std::string& shown, std::uint64_t& size,
			const DeviceDiscoveryPaths& paths = {});

		/**
		 * @brief Checks that an ISO fits on a device.
		 *
		 * @param wt         Active write theme.
		 * @param iso        ISO to be written.
		 * @param device     Device path, used for the message and the drive-name lookup.
		 * @param deviceSize Device capacity in bytes (as returned by checkDevice()).
		 * @return A themed "is too large for" message including both sizes and the
		 *         drive name, or std::nullopt if the ISO fits.
		 */
		std::optional<std::string> checkCapacity(const UI::WriteTheme& wt, const IsoInfo& iso,
			const std::string& device, std::uint64_t deviceSize);
	} // namespace WriteValidation
}
