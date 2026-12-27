// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file writer.cppm
 * @brief Raw image streaming and USB write verification interface.
 */

export module isocmd.backend.write2usb.iso.writer;

import std;
import isocmd.backend.write2usb.state.task;

export {
	/**
	 * @brief Writes an ISO to a target device, dispatching Windows media to the Windows writer.
	 *
	 * The raw path uses direct I/O and an exclusive block-device claim through
	 * writing and optional verification. A conflicting claim causes failure.
	 * Exclusive claiming does not validate device identity.
	 *
	 * @return True after writing and flushing succeed and any requested, supported verification passes.
	 *         Unsupported CPUs skip requested verification (N/A). Failure or cancellation returns false.
	 */
	bool writeIsoToDevice(const std::string& isoPath, const std::string& device, std::size_t progressIndex, std::vector<ProgressInfo>& progressData);
}
