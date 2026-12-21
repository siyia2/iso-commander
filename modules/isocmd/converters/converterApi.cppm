// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file converterApi.cppm
 * @brief Public conversion interface for all eight backends.
 * Declares CCD, NRG, UIF, B5I, CDI and PDI entry points and re-exports
 * the dedicated DAA/GBI and MDF interfaces.
 */

export module isocmd.converters.converterApi;

import std;
export import isocmd.converters.daa2iso;
export import isocmd.converters.mdf2iso;

export {

	/**
	 * @brief Converts a binary sector image (BIN/IMG) into ISO by extracting sector payloads.
	 *
	 * @param ccdPath Path to the source binary sector image (not a textual CCD descriptor).
	 * @param isoPath Destination ISO path. Existing output may be overwritten;
	 *        @ref convertToISO skips existing destinations before dispatch.
	 * @param completedBytes Optional atomic counter incremented by logical output
	 *        bytes processed; may be @c nullptr.
	 * @param cancelled Optional atomic flag recording observed cancellation;
	 *        may be @c nullptr.
	 *
	 * @return @c true on success; @c false on conversion failure or cancellation.
	 *
	 * @note Concurrent calls using distinct source and destination paths are supported;
	 *       callers must coordinate calls sharing either path.
	 */
	bool convertCcdToIso(const std::string& ccdPath, const std::string& isoPath, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/**
	 * @brief Extracts the selected NRG (Nero) data track into an ISO file.
	 *
	 * @param inputFile Path to the source NRG image.
	 * @param outputFile Destination ISO path. Existing output may be overwritten;
	 *        @ref convertToISO skips existing destinations before dispatch.
	 * @param completedBytes Optional atomic counter incremented by logical output
	 *        bytes processed; may be @c nullptr.
	 * @param cancelled Optional atomic flag recording observed cancellation;
	 *        may be @c nullptr.
	 *
	 * @return @c true on success; @c false on conversion failure or cancellation.
	 */
	bool convertNrgToIso(const std::string& inputFile, const std::string& outputFile, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/**
	 * @brief Estimates the ISO payload length from the NRG track boundaries.
	 *
	 * @param path Path to the source NRG image.
	 * @return Estimated ISO payload size in bytes, or zero if no valid size
	 *         can be determined.
	 */
	std::size_t estimateNrgIsoBytes(const std::string& path);

	/**
	 * @brief Estimates the reconstructed ISO size from the validated block index.
	 *
	 * @param path Path to the source UIF image.
	 * @return Estimated ISO payload size in bytes, or zero if no valid size
	 *         can be determined.
	 */
	std::size_t estimateUifIsoBytes(const std::string& path);

	/**
	 * @brief Reconstructs an unencrypted ISO-type UIF image from validated blocks.
	 *
	 * @param path Path to the source UIF image.
	 * @param destination Destination ISO path. Existing output may be overwritten;
	 *        @ref convertToISO skips existing destinations before dispatch.
	 * @param completedBytes Optional atomic counter incremented by logical output
	 *        bytes processed; may be @c nullptr.
	 * @param cancelled Optional atomic flag recording observed cancellation;
	 *        may be @c nullptr.
	 *
	 * @return @c true on success; @c false on conversion failure or cancellation.
	 */
	bool convertUifToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/**
	 * @brief Estimates the extracted ISO size of a B5I/BWI image.
	 *
	 * @param path Path to the source B5I/BWI image.
	 * @return Estimated ISO payload size in bytes, or zero if no valid size
	 *         can be determined.
	 */
	std::size_t estimateB5iIsoBytes(const std::string& path);

	/**
	 * @brief Estimates the extracted ISO size of a CDI image.
	 *
	 * @param path Path to the source CDI image.
	 * @return Estimated ISO payload size in bytes, or zero if no valid size
	 *         can be determined.
	 */
	std::size_t estimateCdiIsoBytes(const std::string& path);

	/**
	 * @brief Extracts ISO payloads from a supported BlindWrite B5I/BWI data image.
	 *
	 * @param path Path to the source B5I/BWI image.
	 * @param destination Destination ISO path. Existing output may be overwritten;
	 *        @ref convertToISO skips existing destinations before dispatch.
	 * @param completedBytes Optional atomic counter incremented by logical output
	 *        bytes processed; may be @c nullptr.
	 * @param cancelled Optional atomic flag recording observed cancellation;
	 *        may be @c nullptr.
	 *
	 * @return @c true on success; @c false on conversion failure or cancellation.
	 */
	bool convertB5iToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/**
	 * @brief Extracts ISO payloads from a supported DiscJuggler CDI data image.
	 *
	 * @param path Path to the source CDI image.
	 * @param destination Destination ISO path. Existing output may be overwritten;
	 *        @ref convertToISO skips existing destinations before dispatch.
	 * @param completedBytes Optional atomic counter incremented by logical output
	 *        bytes processed; may be @c nullptr.
	 * @param cancelled Optional atomic flag recording observed cancellation;
	 *        may be @c nullptr.
	 *
	 * @return @c true on success; @c false on conversion failure or cancellation.
	 */
	bool convertCdiToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/**
	 * @brief Estimates the extracted ISO size of a PDI image.
	 *
	 * @param path Path to the source PDI image.
	 * @return Estimated ISO payload size in bytes, or zero if no valid size
	 *         can be determined.
	 */
	std::size_t estimatePdiIsoBytes(const std::string& path);

	/**
	 * @brief Extracts ISO payloads from a supported Pinnacle InstantCopy PDI data image.
	 *
	 * @param path Path to the source PDI image.
	 * @param destination Destination ISO path. Existing output may be overwritten;
	 *        @ref convertToISO skips existing destinations before dispatch.
	 * @param completedBytes Optional atomic counter incremented by logical output
	 *        bytes processed; may be @c nullptr.
	 * @param cancelled Optional atomic flag recording observed cancellation;
	 *        may be @c nullptr.
	 *
	 * @return @c true on success; @c false on conversion failure or cancellation.
	 */
	bool convertPdiToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

}
