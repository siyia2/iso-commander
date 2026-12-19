// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mainUI.cppm
 * @brief Interactive USB device selection and write confirmation.
 */

export module isocmd.write2usb.ui.mainUI;

import std;
import isocmd.write2usb.state.writeState;

export {
	/**
	 * @brief Runs the interactive ISO-to-device mapping and confirmation flow.
	 */
	std::vector<std::pair<IsoInfo, std::string>> collectDeviceMappings(
		const std::vector<IsoInfo>& selectedIsos);

	namespace WriteMapping {
		using Discover = std::vector<std::string> (*)();
		using Validate = std::vector<std::pair<IsoInfo, std::string>> (*)(
			const std::vector<std::pair<std::size_t, std::string>>&, const std::vector<IsoInfo>&,
			bool, std::vector<std::string>&);

		/**
		 * @brief Collect and validate mappings using the supplied device discovery callbacks.
		 */
		std::vector<std::pair<IsoInfo, std::string>> collectWithDevices(
			const std::vector<IsoInfo>&, Discover, Validate, bool noPermissions);
	}


}
