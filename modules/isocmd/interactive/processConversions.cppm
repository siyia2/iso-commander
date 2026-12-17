// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file processConversions.cppm
 * @brief Interactive conversion scheduling and progress reporting.
 */

export module isocmd.interactive.processConversions;

import std;
import isocmd.converters.shared.imageFormat;

export {

	/**
	 * @brief Processes a user selection for converting images to ISO.
	 */
	void processInputForConversions(const std::string& input, std::vector<std::string>& fileList,
		ImageFormat mode, bool& verbose);

}
