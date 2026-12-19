// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file writer.cppm
 * @brief Raw image streaming and USB write verification interface.
 */

export module isocmd.write2usb.writer.writer;

import std;
import isocmd.write2usb.state.writeState;

export {
	/**
	 * @brief Performs the actual write2usb.
	 */
	bool writeIsoToDevice(const std::string& isoPath, const std::string& device, std::size_t progressIndex, std::vector<ProgressInfo>& progressData);


}
