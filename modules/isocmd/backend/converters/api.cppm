// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file api.cppm
 * @brief Entry points for CCD, NRG, UIF, B5I, CDI and PDI conversion.
 * DAA/GBI and MDF entry points belong to their dedicated modules.
 *
 * Converters return false on failure or cancellation. The optional counters
 * accumulate logical output bytes and latch observed cancellation. Direct calls
 * may overwrite the destination. convertToISO stages output and skips existing
 * destinations. Coordinate concurrent calls that share paths. Size estimates
 * return zero when a valid payload length cannot be determined.
 */

export module isocmd.backend.converters.api;

import std;
import isocmd.backend.infra.cancellation;

namespace conversion_detail {
	/**
	 * @brief Let NRG and UIF validate their metadata before opening the destination.
	 * Remove output only after a successful open, including on exceptions or close failure.
	 */
	template <class Extract>
	bool extractValidated(const std::string& path, const std::string& destination,
		std::atomic<bool>* cancelled, Extract extract) {
		std::error_code ec;
		if (GlobalState::observeCancellation(cancelled) || std::filesystem::equivalent(path, destination, ec)) {
			return false;
		}
		bool created = false;
		try {
			std::ifstream input(path, std::ios::binary);
			if (!input) {
				return false;
			}
			auto write = [&](auto transfer) {
				if (GlobalState::observeCancellation(cancelled)) {
					return false;
				}
				std::ofstream output(destination, std::ios::binary | std::ios::trunc);
				if (!output) {
					return false;
				}
				created = true;
				const bool ok = transfer(output);
				output.close();
				return ok && output && !GlobalState::observeCancellation(cancelled);
			};
			if (extract(input, write)) {
				return true;
			}
		} catch (const std::exception&) {
			// The operation layer reports conversion failures.
		}
		if (created) {
			std::filesystem::remove(destination, ec);
		}
		return false;
	}
} // namespace conversion_detail

export {
	/** @brief Converts a binary sector image (BIN/IMG) into ISO by extracting sector payloads. */
	bool convertCcdToIso(const std::string& ccdPath, const std::string& isoPath, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/** @brief Extracts the selected NRG (Nero) data track into an ISO file. */
	bool convertNrgToIso(const std::string& inputFile, const std::string& outputFile, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/** @brief Estimates the ISO payload length from the NRG track boundaries. */
	std::size_t estimateNrgIsoBytes(const std::string& path);

	/** @brief Estimates the reconstructed ISO size from the validated block index. */
	std::size_t estimateUifIsoBytes(const std::string& path);

	/** @brief Reconstructs an unencrypted ISO-type UIF image from validated blocks. */
	bool convertUifToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/** @brief Estimates the extracted ISO size of a B5I/BWI image. */
	std::size_t estimateB5iIsoBytes(const std::string& path);

	/**
	 * @brief Estimate the logical ISO length, including any sparse session prefix.
	 * @return Bytes in the detected layout, or zero if detection fails.
	 * Individual sector checks during extraction can still fail.
	 */
	std::size_t estimateCdiIsoBytes(const std::string& path);

	/** @brief Extracts ISO payloads from a supported BlindWrite B5I/BWI data image. */
	bool convertB5iToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/**
	 * @brief Extract a single CDI data track or the supported v3.5 audio/data session.
	 *
	 * @param path Source DiscJuggler image.
	 * @param destination Output path opened with truncation after layout detection.
	 * @param completedBytes Optional cumulative counter including the logical prefix.
	 * @param cancelled Optional flag set when cancellation is observed.
	 * @return True after extraction and close succeed without observed cancellation.
	 * @note Audio is omitted. For the two-session layout, descriptor copies at
	 * sector 16 expose the volume while data retains its absolute sector addresses.
	 */
	bool convertCdiToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

	/** @brief Estimates the extracted ISO size of a PDI image. */
	std::size_t estimatePdiIsoBytes(const std::string& path);

	/** @brief Extracts ISO payloads from a supported Pinnacle InstantCopy PDI data image. */
	bool convertPdiToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);
}
