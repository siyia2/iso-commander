// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.write2usb.writer.writer;

import std;
import isocmd.write2usb.util.writeState;

export extern "C++" {
/**
 * Performs the actual write2usb.
 */
bool writeIsoToDevice(const std::string& isoPath, const std::string& device, std::size_t progressIndex, std::vector<ProgressInfo>& progressData);


} // extern "C++"
