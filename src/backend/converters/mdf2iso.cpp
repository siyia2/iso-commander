// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mdf2iso.cpp
 * @brief MDF sector detection and batched ISO payload extraction.
 */
// Modified for ISO Commander; modified version dated 2026-11-30.
// ISO Commander port: GPL-3.0-or-later.
// The original GPL-2.0-or-later copyright and license notice below is retained for attribution.

module isocmd.backend.converters.mdf2iso;

import std;
import isocmd.backend.converters.shared.descriptors;
import isocmd.backend.converters.decoding.sessions;
import isocmd.backend.converters.decoding.legacySector;
import isocmd.backend.infra.cancellation;

namespace fs = std::filesystem;

/**
 * Special thanks to Salvatore Santagati (mdf2iso).
 * Original code modernized and ported to C++.
 */

/*
    Copyright (C) 2004,2005 Salvatore Santagati
    <salvatore.santagati@gmail.com>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
    GNU General Public License for more details.
 */

/**
 * @brief Detects the MDF sector layout using the original mdf2iso signatures.
 *
 * Checks the first CD-ROM sync pattern and the 12-byte pattern at offset
 * 2352 to distinguish raw data sectors from MDF data and audio sectors.
 * Unrecognized layouts and incomplete signature reads are rejected.
 *
 * @param[in,out] mdfFile Open, seekable binary input stream for the MDF image.
 * @return true if a supported sector layout is identified.
 * @note The input stream position is modified during detection.
 */
bool MdfTypeInfo::determineMdfType(std::ifstream& mdfFile) {
	static constexpr char kSyncPattern[] =
		"\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00";
	static constexpr char kMdfDataPattern[] =
		"\x80\xc0\x80\x80\x80\x80\x80\xc0\x80\x80\x80\x80";
	static constexpr char kMdfAudioPattern[] =
		"\x80\x80\x80\x80\x80\x80\x80\xc0\x80\x80\x80\x80";
	char buf[12];

	mdfFile.seekg(0);
	if (!mdfFile.read(buf, sizeof(buf))) {
		return false;
	}

	const bool hasSync = std::memcmp(kSyncPattern, buf, sizeof(buf)) == 0;
	mdfFile.seekg(2352);
	if (!mdfFile.read(buf, sizeof(buf))) {
		return false;
	}

	if (hasSync && std::memcmp(kMdfDataPattern, buf, sizeof(buf)) == 0) {
		seek_head = 16;
		sector_data = 2048;
		seek_ecc = 384;
		sector_size = 2448;
	} else if (hasSync && std::memcmp(kSyncPattern, buf, sizeof(buf)) == 0) {
		seek_head = 16;
		sector_data = 2048;
		seek_ecc = 288;
		sector_size = 2352;
	} else if (!hasSync && std::memcmp(kMdfAudioPattern, buf, sizeof(buf)) == 0) {
		seek_head = 0;
		sector_data = 2352;
		seek_ecc = 96;
		sector_size = 2448;
	} else {
		return false;
	}

	return true;
}

namespace {
	/**
	 * @brief Checks and latches the global operation cancellation flag.
	 *
	 * @return true if cancellation was requested, false otherwise.
	 */
	bool consumeCancellationFlag(std::atomic<bool>* cancelled) {
		if (GlobalState::observeCancellation(cancelled)) {
			GlobalState::g_operationCancelled.store(true);
			return true;
		}

		return false;
	}

	/**
	 * @brief Closes the output ISO stream and deletes any partial file.
	 *
	 * @param[in,out] isoFile Output file stream for the target ISO image.
	 * @param[in] isoPath Filesystem path to the target ISO image to remove.
	 * @return Always returns false to indicate an aborted conversion.
	 */
	bool abortConversion(std::fstream& isoFile, const std::string& isoPath) {
		isoFile.close();
		fs::remove(isoPath);
		return false;
	}

	/**
	 * @brief Evaluates the primary volume descriptor region at byte offset 32768.
	 *
	 * @param[in,out] mdfFile Open binary input stream for the MDF image.
	 * @return true if the header check passes, false on read failure or matched signature.
	 */
	bool validateHeaderOffset(std::ifstream& mdfFile) {
		mdfFile.seekg(32768);

		char buf[8];

		return mdfFile.read(buf, sizeof(buf)) &&
			std::memcmp("\x01" "CD001" "\x01\x00", buf, sizeof(buf)) != 0;
	}

	/** @brief Select the payload per sector, leaving standalone audio bytes untouched. */
	const char* mdfPayload(const char* sector, const MdfTypeInfo& layout) {
		if (!layout.seek_head) {
			return sector;
		}
		const std::size_t offset = sector[15] == 2 ? 24 : 16;
		const isocmd_legacy_sector::LegacySectorLayout data{0, 1, layout.sector_size, offset};
		return data.validSector(sector) ? sector + offset : nullptr;
	}

	/**
	 * @brief Extracts sector data payloads from the MDF stream and writes them to the ISO stream.
	 *
	 * @param cancelled Optional flag recording cancellation observed during conversion.
	 * @param[in,out] mdfFile Source MDF binary input stream.
	 * @param[in,out] isoFile Destination ISO binary output stream.
	 * @param[in] isoPath Path to the destination ISO file (used on cancellation cleanup).
	 * @param[in] layout Resolved sector geometry for extracting payloads from sequential blocks.
	 * @param[in] sectorCount Total number of sectors to process.
	 * @param[in,out] completedBytes Optional atomic counter incremented by payload bytes written.
	 * @return true if all sectors are written without error or cancellation, false otherwise.
	 */
	bool copySectors(
		std::ifstream& mdfFile,
		std::fstream& isoFile,
		const std::string& isoPath,
		const MdfTypeInfo& layout,
		std::size_t sectorCount,
		std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled) {
		constexpr std::size_t sectorsPerBatch = 64;
		std::vector<char> rawBuffer(sectorsPerBatch * layout.sector_size);
		std::vector<char> payloadBuffer(sectorsPerBatch * layout.sector_data);

		while (sectorCount > 0) {
			if (consumeCancellationFlag(cancelled)) {
				return abortConversion(isoFile, isoPath);
			}

			const auto count = std::min(sectorCount, sectorsPerBatch);
			const auto rawBytes = count * layout.sector_size;
			const auto payloadBytes = count * layout.sector_data;
			if (!mdfFile.read(rawBuffer.data(), rawBytes)) {
				return false;
			}

			for (std::size_t i = 0; i < count; ++i) {
				const char* source = mdfPayload(rawBuffer.data() + i * layout.sector_size, layout);
				if (!source) {
					return abortConversion(isoFile, isoPath);
				}
				char* destination = payloadBuffer.data() + i * layout.sector_data;
				// Avoid the explicit memcpy call: Alpine GCC 15.2 static LTO builds
				// were observed to eliminate it, leaving the output buffer zeroed.
				for (std::size_t j = 0; j < layout.sector_data; ++j) {
					destination[j] = source[j];
				}
			}

			if (consumeCancellationFlag(cancelled)) {
				return abortConversion(isoFile, isoPath);
			}

			if (!isoFile.write(payloadBuffer.data(), payloadBytes)) {
				return false;
			}

			if (completedBytes) {
				completedBytes->fetch_add(payloadBytes, std::memory_order_relaxed);
			}

			sectorCount -= count;
		}

		return true;
	}
} // namespace

/**
 * @brief Converts an MDF disc image into an ISO image by stripping sector headers and ECC data.
 *
 * - @p completedBytes Optional atomic byte counter updated as payload data is written.
 * @return true if conversion completes successfully, false on I/O failure or cancellation.
 */
bool convertMdfToIso(
	const std::string& mdfPath,
	const std::string& isoPath,
	std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled) {
	if (const auto result = isocmd_descriptors::convert(mdfPath, isoPath, completedBytes, cancelled)) {
		return *result;
	}
	if (consumeCancellationFlag(cancelled)) {
		return false;
	}

	std::ifstream mdfFile(mdfPath, std::ios::binary);

	if (!mdfFile.is_open() || !validateHeaderOffset(mdfFile)) {
		return false;
	}

	if (consumeCancellationFlag(cancelled)) {
		return false;
	}

	MdfTypeInfo layout;

	if (!layout.determineMdfType(mdfFile)) {
		return false;
	}

	std::fstream isoFile(isoPath, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);

	if (!isoFile.is_open()) {
		return false;
	}

	mdfFile.seekg(0, std::ios::end);

	const std::size_t sourceLength =
		static_cast<std::size_t>(mdfFile.tellg()) / layout.sector_size;

	mdfFile.seekg(0, std::ios::beg);

	const bool copied = copySectors(mdfFile, isoFile, isoPath, layout, sourceLength, completedBytes, cancelled);
	if (!copied) {
		return false;
	}
	if (layout.sector_data == 2048 && !isocmd_sessions::Image::finishFlat(isoFile, cancelled)) {
		return abortConversion(isoFile, isoPath);
	}
	isoFile.close();
	return isoFile.good();
}
