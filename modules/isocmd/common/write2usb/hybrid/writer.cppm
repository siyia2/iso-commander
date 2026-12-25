// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file writer.cppm
 * @brief Raw image streaming and USB write verification interface.
 */

export module isocmd.common.write2usb.hybrid.writer;

import std;
import isocmd.common.write2usb.state.task;

export {
	/**
	 * @brief Writes an ISO to a target device, dispatching Windows media to the Windows writer.
	 *
	 * The raw path uses direct I/O and an exclusive block-device claim through
	 * writing and optional verification. A conflicting claim causes failure.
	 * Exclusive claiming does not validate device identity.
	 *
	 * @return True on successful writing and requested verification; false on failure or cancellation.
	 */
	bool writeIsoToDevice(const std::string& isoPath, const std::string& device, std::size_t progressIndex, std::vector<ProgressInfo>& progressData);
}
