// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file engine.cppm
 * @brief File transfer routines for Windows installation media.
 */

export module isocmd.backend.write2usb.windows.engine;

import std;

export {
	/**
	 * Internal Windows writer implementation
	 */

	namespace write2usb_detail {
		/**
		 * @brief Layout variants that drive partitioning and copy strategy.
		 */
		enum class IsoType {
			WindowsInstall,
			FatOnly
		};

		/**
		 * @brief A single file or directory discovered during the ISO tree walk.
		 */
		struct IsoCopyEntry {
			std::filesystem::path src;
			std::filesystem::path dst;
			std::uint64_t size;
			bool isDir;
		};

		/** @brief Check both volume budgets before modifying the target. */
		bool payloadFits(IsoType layout, std::uint64_t capacity,
			std::span<const IsoCopyEntry> fat, std::span<const IsoCopyEntry> ntfs);
	} // namespace write2usb_detail

	namespace windowsWriter_engine::copy {
		inline constexpr std::size_t kBufferSize       = 4 * 1024 * 1024;
		inline constexpr std::size_t kFatBufferSize    = 4 * 1024 * 1024;
		inline constexpr std::size_t kBufferedSyncSize = 4 * 1024 * 1024;
		inline constexpr std::size_t kBufferAlign      = 4096;

		/**
		 * @brief Optional checksum, write mode and cancellation inputs.
		 */
		struct CopyOptions {
			std::vector<std::uint64_t>* checksums = nullptr;
			bool buffered = true;
			std::stop_token cancelToken = {};
			std::atomic<bool>* cancelObserved = nullptr;
		};

		/**
		 * @brief Iterates one entry list, creating directories and copying files.
		 *
		 * Buffered writes are the default, bypassing direct I/O alignment and
		 * preallocation, with rolling 4 MiB sync_file_range writeback pacing.
		 * In direct mode, NTFS-bound files use aligned O_DIRECT with best-effort
		 * preallocation; FAT32-bound files use aligned O_DIRECT with bounded
		 * chunk initialization.
		 * Multi-chunk files overlap source reads and checksumming with ordered writes
		 * using two aligned buffers; single-chunk files remain synchronous.
		 *
		 * @param buf Transfer buffer used for the requested bytes.
		 * @param bufferSize Usable capacity of the transfer buffer in bytes.
		 * @param entries Source files selected for this copy pass.
		 * @param isoType Installer layout that determines file routing.
		 * @param ntfsMnt Mount directory for the NTFS target.
		 * @param totalAccumulator Shared count of bytes processed across copy passes.
		 * @param options Optional CRC-64 output, buffered/direct mode and cancellation state.
		 * @return false on the first copy failure or cancellation; true otherwise.
		 */
		bool processEntries(const std::vector<write2usb_detail::IsoCopyEntry>& entries,
			write2usb_detail::IsoType isoType,
			const std::string& ntfsMnt,
			std::size_t bufferSize,
			char* buf,
			std::atomic<std::uint64_t>& totalAccumulator,
			const CopyOptions& options = {});
	} // namespace windowsWriter_engine::copy
}
