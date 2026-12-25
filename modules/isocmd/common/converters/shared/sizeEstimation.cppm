// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file sizeEstimation.cppm
 * @brief Output size estimates for conversion progress reporting.
 */

export module isocmd.common.converters.shared.sizeEstimation;

import std;
import isocmd.common.converters.shared.imageFormat;

export {
	/**
	 * @brief Estimates the output bytes for files matching the selected backend(s).
	 */
	std::size_t estimateConversionBatchBytes(const std::vector<std::string>& files, ImageFormat format);

	/**
	 * @brief Sum estimated output bytes for the planned conversions.
	 */
	std::size_t estimateConversionBatchBytes(const std::vector<std::string>& files,
		std::initializer_list<ImageFormat> formats);
}
