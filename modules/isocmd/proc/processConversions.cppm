// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.proc.processConversions;

import std;
import isocmd.converters.shared.imageFormat;

export extern "C++" {

/// Processes a user selection for converting images to ISO.
void processInputForConversions(const std::string& input, std::vector<std::string>& fileList,
                                ImageFormat mode, bool& verbose);

} // extern "C++"
