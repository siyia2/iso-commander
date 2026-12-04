// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.converters.shared.sizeEstimation;

import std;
import isocmd.converters.shared.imageFormat;

export extern "C++" {

/// Estimates the output bytes for files matching the selected backend(s).
std::size_t estimateConversionBatchBytes(const std::vector<std::string>& files, ImageFormat format);
std::size_t estimateConversionBatchBytes(const std::vector<std::string>& files,
                                         std::initializer_list<ImageFormat> formats);

} // extern "C++"
