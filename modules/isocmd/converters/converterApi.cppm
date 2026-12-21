// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file converterApi.cppm
 * @brief Direct conversion entry points for CCD, NRG, UIF, B5I, CDI and PDI.
 */

export module isocmd.converters.converterApi;

import std;
export import isocmd.converters.daa2iso;
export import isocmd.converters.mdf2iso;

export {

	/**
	 * @brief Converts a binary sector image into a plain ISO by extracting sector payloads.
	 *
	 * @param cancelled Optional flag recording cancellation observed during conversion.
	 * @param ccdPath         Path to the source binary sector image (not a textual descriptor).
	 * @param isoPath         Destination ISO path. The backend itself overwrites an
	 *                        existing file; @ref convertToISO skips such jobs beforehand.
	 * @param completedBytes  Optional atomic counter incremented by the number of
	 *                        bytes processed; may be @c nullptr when progress
	 *                        reporting is not required.
	 *
	 * @return @c true on success; @c false if the source is unreadable, the
	 *         backend reports an error, or the operation is cancelled.
	 *
	 * @note Thread-safety: safe to invoke concurrently for distinct (ccdPath, isoPath)
	 *       pairs; concurrent calls sharing either path are the caller's responsibility.
	 */
	bool convertCcdToIso(const std::string& ccdPath, const std::string& isoPath, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/**
	 * @brief Converts an NRG (Nero) image into a plain ISO.
	 *
	 * @param cancelled Optional flag recording cancellation observed during conversion.
	 * @param inputFile       Path to the source @c .nrg file.
	 * @param outputFile      Destination ISO path. The backend overwrites an existing file;
	 *                        @ref convertToISO skips such jobs beforehand.
	 * @param completedBytes  Optional atomic counter incremented by the number of
	 *                        bytes processed; may be @c nullptr.
	 *
	 * @return @c true on success; @c false on read error, invalid NRG layout, or
	 *         cancellation.
	 */
	bool convertNrgToIso(const std::string& inputFile, const std::string& outputFile, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/**
	 * @brief Estimate the ISO payload length from the NRG track boundaries.
	 */
	std::size_t estimateNrgIsoBytes(const std::string& path);

	/**
	 * @brief Estimates the reconstructed ISO size from the validated block index.
	 */
	std::size_t estimateUifIsoBytes(const std::string& path);

	/**
	 * @brief Reconstruct the ISO payload from validated UIF blocks.
	 */
	bool convertUifToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/**
	 * @brief Estimates the extracted ISO size of a B5I/BWI image, or zero on rejection.
	 */
	std::size_t estimateB5iIsoBytes(const std::string& path);

	/**
	 * @brief Estimates the extracted ISO size of a CDI image, or zero on rejection.
	 */
	std::size_t estimateCdiIsoBytes(const std::string& path);

	/**
	 * @brief Converts a supported BlindWrite raw data image into ISO.
	 */
	bool convertB5iToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/**
	 * @brief Converts a supported DiscJuggler data image into ISO.
	 */
	bool convertCdiToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/**
	 * @brief Estimates the extracted ISO size of a PDI image, or zero on rejection.
	 */
	std::size_t estimatePdiIsoBytes(const std::string& path);

	/**
	 * @brief Converts a supported Pinnacle InstantCopy data image into ISO.
	 */
	bool convertPdiToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

}
