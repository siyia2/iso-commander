// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file convert.cppm
 * @brief Processes interactive user input into image conversion batches,
 *        coordinating execution, progress and result collection.
 */

export module isocmd.frontend.tui.ops.convert;

import std;
import isocmd.backend.converters.shared.imageFormat;

export {
	/**
	 * @brief Processes a user selection for converting images to ISO.
	 */
	void processInputForConversions(const std::string& input, const std::vector<std::string>& fileList,
		ImageFormat mode, bool& verbose);
}
