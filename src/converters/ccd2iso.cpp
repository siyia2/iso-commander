// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file ccd2iso.cpp
 * @brief CloneCD image conversion to ISO sectors.
 */
// Modified for ISO Commander; modified version dated 2026-11-30.
// ISO Commander port: GPL-3.0-or-later.
// The original GPL-2.0-or-later copyright and license notice below is retained for attribution.

module isocmd.converters.formats;

import std;

import isocmd.converters.ccd2iso;
import isocmd.core.cancellation;

namespace fs = std::filesystem;

// Special thanks to Danny Kurniawan and Kerry Harris (ccd2iso).

/***************************************************************************
 *   Copyright (C) 2003 by Danny Kurniawan                                 *
 *   danny_kurniawan@users.sourceforge.net                                 *
 *                                                                         *
 *   Contributors:                                                         *
 *   - Kerry Harris <tomatoe-source@users.sourceforge.net>                 *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.             *
 ***************************************************************************/

/**
 * @brief Observe cancellation and remove the partial CloneCD output when requested.
 */
static bool cancelCcdOutput(std::ofstream& isoFile, const std::string& isoPath,
                            std::atomic<bool>* cancelled) {

	if (!GlobalState::observeCancellation(cancelled)) return false;
	isoFile.close();
	fs::remove(isoPath);
	GlobalState::g_operationCancelled.store(true);
	return true;
}

namespace {

	struct CcdBatch {
		static constexpr std::size_t capacity = 64;
		CcdSector sectors[capacity];
		char payload[capacity * DATA_SIZE];

		std::size_t read(std::ifstream& input) {
			input.read(reinterpret_cast<char*>(sectors), sizeof sectors);
			return static_cast<std::size_t>(input.gcount()) / sizeof(CcdSector);
		}

		// Leave the first marker or invalid mode for the caller to distinguish.
		std::size_t pack(std::size_t count) {
			for (std::size_t i = 0; i < count; ++i) {
				const auto mode = sectors[i].mode();
				if (mode != 1 && mode != 2) return i;
				std::copy_n(sectors[i].payload(), DATA_SIZE, payload + i * DATA_SIZE);
			}
			return count;
		}
	};

} // namespace

/**
 * @brief Converts a CloneCD (.img/.ccd raw sector stream) disc image into a raw ISO image.
 *
 * Reads sequential `CcdSector` records from `ccdPath`, extracts payload data of size
 * `DATA_SIZE` for Mode 1 and Mode 2 sectors, and writes them to `isoPath`. Encountering
 * sector mode `0xE2` ends the stream. At least one complete data sector is required.
 * An incomplete trailing sector after valid data is ignored.
 *
 * The function polls `GlobalState::g_operationCancelled` before and during sector
 * processing. If cancellation is detected after opening the output file, the stream is
 * closed and the partial output file at `isoPath` is removed before returning `false`.
 *
 * - @p ccdPath Path to the source binary sector image file.
 * - @p isoPath Destination path for the generated ISO output file.
 * - @p completedBytes Optional atomic counter incremented by the bytes written
 *             after each successful batch using relaxed memory ordering.
 *             May be `nullptr` if progress tracking is not needed.
 *
 * @return True after writing at least one payload and closing the output successfully.
 *         Cancellation, unsupported sector modes and I/O errors return false.
 *
 * @note Cancellation removes the partial output. The batch caller cleans up other failures.
 */
bool convertCcdToIso(
	const std::string& ccdPath,
	const std::string& isoPath,
	std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled) {

	if (GlobalState::observeCancellation(cancelled)) {
		GlobalState::g_operationCancelled.store(true);
		return false;
	}

	std::ifstream ccdFile(ccdPath, std::ios::binary);
	auto batch = std::make_unique_for_overwrite<CcdBatch>();
	auto count = batch->read(ccdFile);
	if (!count || batch->sectors[0].mode() == 0xe2) return false;

	std::ofstream isoFile(isoPath, std::ios::binary);
	if (!isoFile) return false;

	while (count) {
		if (cancelCcdOutput(isoFile, isoPath, cancelled)) return false;
		const auto packed = batch->pack(count);
		const auto bytes = packed * DATA_SIZE;
		if (bytes) isoFile.write(batch->payload, bytes);
		if (cancelCcdOutput(isoFile, isoPath, cancelled) || !isoFile) return false;
		if (completedBytes) completedBytes->fetch_add(bytes, std::memory_order_relaxed);
		if (cancelCcdOutput(isoFile, isoPath, cancelled)) return false;
		if (packed < count) {
			if (batch->sectors[packed].mode() != 0xe2) return false;
			break;
		}
		count = batch->read(ccdFile);
	}

	isoFile.close();
	return !ccdFile.bad() && !isoFile.fail();
}
