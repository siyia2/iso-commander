// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file ccd2iso.cpp
 * @brief CloneCD image conversion to ISO sectors.
 */
// Modified for ISO Commander; modified version dated 2026-11-30.
// ISO Commander port: GPL-3.0-or-later.
// The original GPL-2.0-or-later copyright and license notice below is retained for attribution.

module isocmd.backend.converters.api;

import std;
import isocmd.backend.converters.shared.descriptors;
import isocmd.backend.converters.decoding.sessions;

import isocmd.backend.converters.ccd2iso;
import isocmd.backend.infra.cancellation;
import isocmd.backend.platform.posix;

namespace fs = std::filesystem;

/**
 * Special thanks to Danny Kurniawan and Kerry Harris (ccd2iso).
 */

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
static bool cancelCcdOutput(std::fstream& isoFile, const std::string& isoPath,
                            std::atomic<bool>* cancelled) {
	if (!GlobalState::observeCancellation(cancelled)) {
		return false;
	}
	isoFile.close();
	fs::remove(isoPath);
	GlobalState::g_operationCancelled.store(true);
	return true;
}

namespace {
	/** @brief Reuse sector and payload buffers and retain the read size after an I/O retry. */
	struct CcdBatch {
		static constexpr std::size_t capacity = 64;
		CcdSector sectors[capacity];
		char payload[capacity * DATA_SIZE];

		bool readFailed = false;
		std::size_t readSize = sizeof sectors;

		/** @brief Read complete sectors, falling back to single-sector reads on an initial EIO. */
		std::size_t read(int fd) {
			auto* data = reinterpret_cast<char*>(&sectors);
			std::size_t used = 0;
			std::size_t limit = readSize;
			while (used < limit) {
				const auto n = posix::read(fd, data + used, limit - used);
				if (n < 0) {
					if (posix::error() == posix::kEINTR) {
						continue;
					}
					if (posix::error() == posix::kEIO && !used && readSize > sizeof(CcdSector)) {
						readSize = sizeof(CcdSector);
						limit = readSize;
						continue;
					}
					readFailed = true;
					break;
				}
				if (!n) {
					break;
				}
				used += static_cast<std::size_t>(n);
				// Return complete sectors promptly. Finish only a split final sector.
				const auto tail = used % sizeof(CcdSector);
				if (!tail) {
					break;
				}
				limit = used + sizeof(CcdSector) - tail;
			}
			return used / sizeof(CcdSector);
		}

		/** @brief Pack the valid prefix and return the index of the first marker or invalid mode. */
		std::size_t pack(std::size_t count) {
			for (std::size_t i = 0; i < count; ++i) {
				const auto mode = sectors[i].mode();
				if (mode != 1 && (mode != 2 || !sectors[i].xaFormOne())) {
					return i;
				}
				std::copy_n(sectors[i].payload(), DATA_SIZE, payload + i * DATA_SIZE);
			}
			return count;
		}

		/** @brief Account only payloads written before cancellation or a write failure. */
		bool write(std::fstream& output, const std::string& path, std::size_t packed,
			std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) const {
			const auto bytes = packed * DATA_SIZE;
			if (bytes) {
				output.write(payload, bytes);
			}
			if (cancelCcdOutput(output, path, cancelled) || !output) {
				return false;
			}
			if (completed) {
				completed->fetch_add(bytes, std::memory_order_relaxed);
			}
			return !cancelCcdOutput(output, path, cancelled);
		}

		/** @brief Extract the remaining batches and finalize the ISO after a valid end of data. */
		bool extract(int fd, std::size_t count, std::fstream& isoFile, const std::string& isoPath,
			std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled) {
			while (count) {
				if (cancelCcdOutput(isoFile, isoPath, cancelled)) {
					return false;
				}
				const auto packed = pack(count);
				if (!write(isoFile, isoPath, packed, completedBytes, cancelled)) {
					return false;
				}
				if (packed < count) {
					// A complete marker precedes any error while finishing a split sector.
					if (sectors[packed].mode() != 0xe2) {
						return false;
					}
					readFailed = false;
					break;
				}
				count = readFailed ? 0 : read(fd);
			}

			const bool ok = !readFailed && isocmd_sessions::Image::finishFlat(isoFile, cancelled);
			isoFile.close();
			if (!ok && !readFailed) {
				std::error_code ec;
				fs::remove(isoPath, ec);
			}
			return ok && !isoFile.fail();
		}
	};
} // namespace

/**
 * @brief Converts a CloneCD (.bin/.img raw sector stream) disc image into a raw ISO image.
 *
 * Reads sequential `CcdSector` records from `ccdPath`, extracts payload data of size
 * `DATA_SIZE` for Mode 1 and XA Mode 2 Form 1 sectors, and writes them to `isoPath`. Encountering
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
	if (const auto result = isocmd_descriptors::convert(ccdPath, isoPath, completedBytes, cancelled)) {
		return *result;
	}
	if (GlobalState::observeCancellation(cancelled)) {
		GlobalState::g_operationCancelled.store(true);
		return false;
	}

	const auto closeInput = [](std::FILE* file) { std::fclose(file); };
	std::unique_ptr<std::FILE, decltype(closeInput)> input(std::fopen(ccdPath.c_str(), "rb"));
	if (!input) {
		return false;
	}
	const int fd = posix::fileno(input.get());
	auto batch = std::make_unique_for_overwrite<CcdBatch>();
	const auto count = batch->read(fd);
	if (!count || batch->sectors[0].mode() == 0xe2) {
		return false;
	}

	std::fstream isoFile(isoPath, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
	if (!isoFile) {
		return false;
	}

	return batch->extract(fd, count, isoFile, isoPath, completedBytes, cancelled);
}
