// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.ops.convert;

import std;
import isocmd.converters.shared.imageFormat;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

/**
 * @brief Shared dependencies and output collection for a conversion batch.
 *
 * Supplies caller-owned counters and optional new/existing regular ISO output collection.
 * All pointed-to objects must outlive the conversion batch.
 *
 * @note When @ref importableOutputPaths is non-null, @ref outPathsMutex
 *       must also be non-null.
 */
struct ConversionBatchData {
	std::atomic<std::size_t>* completedBytes = nullptr;
	std::atomic<std::size_t>* completedTasks = nullptr;
	std::atomic<std::size_t>* failedTasks = nullptr;
	std::atomic<std::size_t>* skippedTasks = nullptr;

	std::vector<std::string>* importableOutputPaths = nullptr;
	std::mutex* outPathsMutex = nullptr;
	std::atomic<std::size_t>* cancelledTasks = nullptr; ///< Cancelled subset of failures.
};

/**
 * @brief Batch-converts disk images into ISO format.
 *
 * For each source path the ISO is written next to the source with the
 * source extension retained as a filename suffix (e.g. `disc_daa.iso` for
 * `disc.daa`). Missing or unreadable sources are recorded as failures, and
 * jobs whose destination ISO already exists are counted
 * separately as skipped. Concurrent jobs in this process targeting the same
 * canonical destination are serialized through conversion and cleanup; unrelated
 * destinations remain parallel. Remaining jobs are recorded as cancelled after a stop request.
 *
 * @param imageFiles Source image paths to convert.
 * @param mode       Selects the conversion backend.
 * @param batchData  Caller-owned counters and optional output collection.
 *                   @c completedTasks, @c failedTasks and @c skippedTasks
 *                   must be non-null.
 */
void convertToISO(
    const std::vector<std::string>& imageFiles,
    ImageFormat mode,
    const ConversionBatchData& batchData);

/**
 * @brief Converts a binary sector image into a plain ISO by extracting sector payloads.
 *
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
 * @brief Converts a DAA/GBI image into a plain ISO.
 *
 * @param inputFile       Path to the source @c .daa or @c .gbi file.
 * @param outputFile      Destination ISO path. The backend overwrites an existing file;
 *                        @ref convertToISO skips such jobs beforehand.
 * @param completedBytes  Optional atomic counter incremented by the number of
 *                        bytes processed; may be @c nullptr.
 *
 * @return @c true on success; @c false on read error, decode failure, or
 *         cancellation.
 */
bool convertDaaToIso(const std::string &inputFile, const std::string &outputFile, std::atomic<std::size_t> *completedBytes, std::atomic<bool>* cancelled = nullptr);

/**
 * @brief Converts an MDF/MDS image pair into a plain ISO.
 *
 * @param mdfPath         Path to the source @c .mdf media file; the sibling
 *                        @c .mds descriptor is located automatically.
 * @param isoPath         Destination ISO path. The backend overwrites an existing file;
 *                        @ref convertToISO skips such jobs beforehand.
 * @param completedBytes  Optional atomic counter incremented by the number of
 *                        bytes processed; may be @c nullptr.
 *
 * @return @c true on success; @c false on read error, descriptor mismatch, or
 *         cancellation.
 */
bool convertMdfToIso(const std::string& mdfPath, const std::string& isoPath, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

/**
 * @brief Converts an NRG (Nero) image into a plain ISO.
 *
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

std::size_t estimateNrgIsoBytes(const std::string& path);
std::size_t estimateUifIsoBytes(const std::string& path);
bool convertUifToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

std::size_t estimateB5iIsoBytes(const std::string& path);
std::size_t estimateCdiIsoBytes(const std::string& path);
bool convertB5iToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);
bool convertCdiToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

std::size_t estimatePdiIsoBytes(const std::string& path);
bool convertPdiToIso(const std::string& path, const std::string& destination, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

} // extern "C++"
