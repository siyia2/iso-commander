// SPDX-License-Identifier: GPL-3.0-or-later

/** @file capacity.cpp
 * @brief Estimate space needed by the two Windows media volumes before wiping.
 */

module isocmd.backend.write2usb.windows.engine;

import std;

namespace write2usb_detail {
	namespace {
		constexpr std::uint64_t mib = 1024 * 1024;

		/** @brief Budget clusters and directory records without summing untrusted sizes. */
		bool fitsVolume(std::span<const IsoCopyEntry> entries, std::uint64_t bytes, bool fat) {
			// FAT32 uses two allocation tables. Allow room for NTFS metadata and its journal.
			const auto reserve = fat ? mib + bytes / 50 : 16 * mib + bytes / 100;
			if (bytes <= reserve) {
				return false;
			}
			auto remaining = bytes - reserve;
			const std::uint64_t cluster = fat && bytes > 8192 * mib ? 32768 : 4096;
			for (const auto& entry : entries) {
				if (fat && entry.size > 0xffffffffULL) {
					return false;
				}
				const auto metadata = entry.isDir ? cluster : (fat ? 672ULL : 1024ULL);
				if (metadata > remaining || entry.size > remaining - metadata) {
					return false;
				}
				remaining -= metadata + entry.size;
				const auto padding = (cluster - entry.size % cluster) % cluster;
				if (padding > remaining) {
					return false;
				}
				remaining -= padding;
			}
			return true;
		}
	} // namespace

	/** @brief Reserve the first MiB and GPT tail, then check each partition independently. */
	bool payloadFits(IsoType layout, std::uint64_t capacity,
		std::span<const IsoCopyEntry> fat, std::span<const IsoCopyEntry> ntfs) {
		const bool full = layout == IsoType::WindowsInstall;
		const auto overhead = (full ? 1026 : 2) * mib;
		if (capacity <= overhead) {
			return false;
		}
		const auto available = capacity - overhead;
		if (!full) {
			return ntfs.empty() && fitsVolume(fat, available, true);
		}
		return fitsVolume(fat, 1024 * mib, true) && fitsVolume(ntfs, available, false);
	}
} // namespace write2usb_detail
