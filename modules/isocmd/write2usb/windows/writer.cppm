// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file writer.cppm
 * @brief Windows installation media creation and partition setup.
 */

export module isocmd.write2usb.windows.writer;

import std;
import isocmd.write2usb.state.task;

export {

	// ------------------- Windows ISO writer (writer.cpp) -------------------

	/**
	 * @brief Writes a Windows-family ISO to a block device by partitioning,
	 *        formatting and copying files.
	 */
	bool writeWindowsIsoToDevice(const std::string& isoPath,
		const std::string& device,
		std::size_t             progressIndex,
		std::vector<ProgressInfo>& progressData);

}
