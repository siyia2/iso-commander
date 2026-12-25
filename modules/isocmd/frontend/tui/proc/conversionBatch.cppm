// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file conversionBatch.cppm
 * @brief Processes interactive user input into image conversion batches,
 *        coordinating execution, progress and result collection.
 */

export module isocmd.frontend.tui.proc.conversionBatch;

import std;
import isocmd.backend.converters.shared.imageFormat;

export {
	/**
	 * @brief Processes a user selection for converting images to ISO.
	 */
	void processInputForConversions(const std::string& input, std::vector<std::string>& fileList,
		ImageFormat mode, bool& verbose);
}
