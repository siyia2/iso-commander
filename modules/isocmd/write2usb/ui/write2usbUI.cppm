// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.write2usb.ui.write2usbUI;

import std;
import isocmd.write2usb.util.writeTypes;

export extern "C++" {
/** @brief Runs the interactive ISO-to-device mapping and confirmation flow. */
std::vector<std::pair<IsoInfo, std::string>> collectDeviceMappings(
    const std::vector<IsoInfo>& selectedIsos);

/** @brief Entry point for the write-to-USB workflow. */
void writeToUsb(const std::string& input, const std::vector<std::string>& isoFiles);

namespace WriteMapping {
	using Discover = std::vector<std::string> (*)();
	using Validate = std::vector<std::pair<IsoInfo, std::string>> (*)(
	    const std::vector<std::pair<std::size_t, std::string>>&, const std::vector<IsoInfo>&,
	    bool, std::vector<std::string>&);
	std::vector<std::pair<IsoInfo, std::string>> collectWithDevices(
	    const std::vector<IsoInfo>&, Discover, Validate, bool noPermissions);
}


} // extern "C++"
