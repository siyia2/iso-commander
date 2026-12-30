// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file sizeEstimation.cpp
 * @brief Format-specific output size estimation for conversion progress.
 */

module isocmd.backend.converters.shared.sizeEstimation;

import std;
import isocmd.backend.converters.shared.descriptors;
import isocmd.backend.converters.ccd2iso;
import isocmd.backend.converters.daa2iso;
import isocmd.backend.converters.mdf2iso;
import isocmd.backend.converters.api;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.text.strings;

/**
 * @brief Get the uncompressed ISO size from a DAA file
 *
 * Reads the DAA file header and extracts the original ISO image size
 * before compression. This is useful for pre-allocating buffers or
 * verifying available disk space before extraction.
 *
 * @param path Path to the DAA file (UTF-8 encoded on applicable platforms)
 * @return Uncompressed ISO size in bytes, or 0 if:
 *         - File cannot be opened
 *         - Read operation fails
 *         - DAA signature is invalid (not "DAA" or "GBI")
 *
 * @note The function automatically handles endianness detection and
 *       byte-swapping based on the host platform.
 *
 * @warning The returned size is the claimed size from the DAA header;
 *          no validation is performed against actual compressed data.
 *
 * @see daa_t::isosize
 */
static std::uint64_t getDaaIsoSize(const std::string& path) {
	std::ifstream f(path, std::ios::binary);
	daa_t daa;
	if (!f.read(reinterpret_cast<char*>(&daa), sizeof(daa))) {
		return 0;
	}

	swap_daa_if_be(&daa, std::endian::native == std::endian::big);

	// Check signature (basic validation)
	if (std::strncmp(reinterpret_cast<const char*>(daa.sign), "DAA", 16) != 0 &&
		std::strncmp(reinterpret_cast<const char*>(daa.sign), "GBI", 16) != 0) {
		return 0;
	}
	return daa.isosize;
}

/**
 * @brief Estimates the output ISO size for a Media Descriptor Image (MDF/MDS) file.
 *
 * Detects sector geometry using @c MdfTypeInfo, determines the file size
 * by seeking to the end of the same input stream, and calculates the output
 * ISO size by multiplying the sector count by the sector data payload size.
 *
 * @param file Absolute path to the MDF file.
 * @return Estimated size in bytes of the resulting ISO, or 0 if file access
 *         fails or sector geometry cannot be determined.
 */
static std::size_t estimateMdfBytes(const std::string& file) {
	if (const auto size = isocmd_descriptors::estimate(file)) {
		return *size;
	}
	std::ifstream mdf(file, std::ios::binary);
	if (!mdf) {
		return 0;
	}

	MdfTypeInfo info;
	if (!info.determineMdfType(mdf)) {
		return 0;
	}

	mdf.seekg(0, std::ios::end);
	std::streampos pos = mdf.tellg();
	if (pos < 0) {
		return 0;
	}

	std::size_t fileSize = static_cast<std::size_t>(pos);
	std::size_t sectors = fileSize / info.sector_size;
	return sectors * info.sector_data;
}

/**
 * @brief Estimates the output ISO size for a Direct Access Archive (DAA/GBI) image file.
 *
 * Delegates size resolution to the underlying @c getDaaIsoSize helper routine.
 *
 * @param file Absolute path to the DAA or GBI file.
 * @return Uncompressed ISO size in bytes, or 0 if extraction fails.
 */
static std::size_t estimateDaaBytes(const std::string& file) {
	std::uint64_t isoSize = getDaaIsoSize(file);
	return (isoSize > 0) ? static_cast<std::size_t>(isoSize) : 0;
}

/**
 * @brief Estimates the output ISO size for raw disc image formats (BIN, IMG).
 *
 * Computes total file sectors based on @c CcdSector geometry and scales them
 * by standard @c DATA_SIZE bytes.
 *
 * @param file Absolute path to the raw image file.
 * @return Estimated size in bytes of the resulting ISO, or 0 on read failure.
 */
static std::size_t estimateBinBytes(const std::string& file) {
	if (const auto size = isocmd_descriptors::estimate(file)) {
		return *size;
	}
	std::ifstream ccd(file, std::ios::binary | std::ios::ate);
	if (!ccd) {
		return 0;
	}
	std::streampos pos = ccd.tellg();
	if (pos <= 0) {
		return 0;
	}
	return (static_cast<std::size_t>(pos) / sizeof(CcdSector)) * DATA_SIZE;
}

/**
 * @brief Extract the lowercase file extension from a file path.
 *
 * Returns an empty string if the path contains no dot separator.
 *
 * @param filePath Path or filename to inspect.
 * @return Lowercase extension without a leading dot, or an empty string if none exists.
 */
static std::string extractLowerExtension(const std::string& filePath) {
	std::string_view filename(filePath);
	const auto slashPos = filename.find_last_of('/');
	if (slashPos != std::string_view::npos) {
		filename.remove_prefix(slashPos + 1);
	}

	const auto dotPos = filename.find_last_of('.');
	if (dotPos == std::string_view::npos) {
		return {};
	}

	std::string ext(filename.substr(dotPos + 1));
	toLowerInPlace(ext);
	return ext;
}

/**
 * @brief Function pointer signature for disc image byte estimators.
 *
 * @param file Absolute path to the disc image file.
 * @return Estimated output size in bytes for the disc image.
 */
using FormatEstimatorFn = std::size_t (*)(const std::string& file);

/**
 * @brief Select the byte estimator for a conversion format.
 */
static FormatEstimatorFn resolveFormatEstimator(std::string_view ext,
	std::initializer_list<ImageFormat> formats) {
	const auto key = isocmd_descriptors::imageKey(ext);
	const auto kind = conversionFormat(key.empty() ? ext : key);
	if (!kind || std::find(formats.begin(), formats.end(), *kind) == formats.end()) {
		return nullptr;
	}
	// Indexed by ImageFormat, independently of menu order.
	static constexpr FormatEstimatorFn estimators[]{
		estimateBinBytes,    estimateMdfBytes,    estimateNrgIsoBytes, estimateDaaBytes,
		estimateUifIsoBytes, estimateB5iIsoBytes, estimateCdiIsoBytes, estimatePdiIsoBytes};
	return estimators[static_cast<std::size_t>(*kind)];
}

/**
 * @brief Sum estimated output bytes for the planned conversions.
 */
std::size_t estimateConversionBatchBytes(const std::vector<std::string>& files,
	std::initializer_list<ImageFormat> formats) {
	std::size_t totalBytes = 0;
	for (const auto& file : files) {
		const auto estimator = resolveFormatEstimator(extractLowerExtension(file), formats);
		std::error_code ec;
		if (estimator && std::filesystem::is_regular_file(std::filesystem::symlink_status(file, ec))) {
			totalBytes += estimator(file);
		}
	}
	return totalBytes;
}

/**
 * @brief Sum estimated output bytes for the planned conversions.
 */
std::size_t estimateConversionBatchBytes(const std::vector<std::string>& files, ImageFormat format) {
	return estimateConversionBatchBytes(files, {format});
}
