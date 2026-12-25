// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mapping.cppm
 * @brief Interactive USB device selection and write confirmation.
 */

export module isocmd.frontend.tui.write2usb.mapping;

import std;
import isocmd.backend.write2usb.device.pairValidation;
import isocmd.backend.write2usb.state.task;

export {
	/**
	 * @brief Runs interactive ISO-to-device mapping, confirmation and final target revalidation.
	 *
	 * A failed final check rejects the entire batch and returns to selection.
	 */
	std::vector<std::pair<IsoInfo, std::string>> collectDeviceMappings(
		const std::vector<IsoInfo>& selectedIsos);

	namespace WriteMapping {
		using Discover = std::vector<std::string> (*)();
		using Validate = std::vector<std::pair<IsoInfo, std::string>> (*)(
			const std::vector<std::pair<std::size_t, std::string>>&, const std::vector<IsoInfo>&,
			bool, std::vector<UsbValidationRecord>&);

		using ValidateConfirmed = std::vector<std::pair<IsoInfo, std::string>> (*)(
			const std::vector<std::pair<std::size_t, std::string>>&, const std::vector<IsoInfo>&,
			bool, std::vector<UsbValidationRecord>&, const std::vector<std::pair<std::string, std::uint64_t>>&);

		/**
		 * @brief Collect, confirm and revalidate mappings using the supplied discovery and validation callbacks.
		 *
		 * After confirmation, compare selected identities and metadata and repeat validation
		 * before returning any mappings.
		 */
		std::vector<std::pair<IsoInfo, std::string>> collectWithDevices(
			const std::vector<IsoInfo>&, Discover, Validate, bool noPermissions,
			ValidateConfirmed validateConfirmed = nullptr);
	} // namespace WriteMapping
}
