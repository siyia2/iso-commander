// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.write2usb.windows.windowsWriter;

import std;
import isocmd.write2usb.util.writeState;

export {

// ------------------- Windows ISO writer (windowsWriter.cpp) -------------------

/**
 * @brief Writes a Windows-family ISO to a block device by partitioning,
 *        formatting and copying files.
 */
bool writeWindowsIsoToDevice(const std::string& isoPath,
                             const std::string& device,
                             std::size_t             progressIndex,
                             std::vector<ProgressInfo>& progressData);

}
