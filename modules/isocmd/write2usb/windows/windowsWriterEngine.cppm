// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file windowsWriterEngine.cppm
 * @brief File transfer routines for Windows installation media.
 */

export module isocmd.write2usb.windows.windowsWriterEngine;

import std;

export {

	// ------------------- Internal Windows writer implementation -------------------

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
			std::unique_ptr<char[]> src, dst;
			std::uint64_t size = 0;
			bool isDir = false;

			IsoCopyEntry() = default;
			IsoCopyEntry(std::string_view source, std::string_view target, std::string_view suffix,
				std::uint64_t bytes, bool directory)
				: src(join(source, {})), dst(join(target, suffix)), size(bytes), isDir(directory) {}

			IsoCopyEntry(const std::filesystem::path& source, const std::filesystem::path& target,
				std::uint64_t bytes, bool directory)
				: IsoCopyEntry(source.native(), target.native(), {}, bytes, directory) {}

			explicit operator bool() const { return src && dst; }

		private:
			// The relative suffix includes its leading slash. Keep both paths NUL-terminated.
			static std::unique_ptr<char[]> join(std::string_view base, std::string_view suffix) {
				constexpr auto limit = std::numeric_limits<std::ptrdiff_t>::max();
				if (base.size() >= limit || suffix.size() >= limit - base.size()) return {};
				const auto length = base.size() + suffix.size();
				auto path = std::unique_ptr<char[]>(new (std::nothrow) char[length + 1]);
				if (!path) return {};
				base.copy(path.get(), base.size());
				if (!suffix.empty()) suffix.copy(path.get() + base.size(), suffix.size());
				path[length] = 0;
				return path;
			}
		};

		/// Grow the ISO manifest without relying on exception-based allocation recovery.
		class IsoEntryList {
			std::unique_ptr<IsoCopyEntry[]> storage;
			std::size_t count = 0, capacity = 0;

			bool grow() {
				constexpr auto limit = std::numeric_limits<std::ptrdiff_t>::max() / sizeof(IsoCopyEntry);
				if (capacity >= limit / 2) return false;
				const auto next = capacity ? capacity * 2 : 16;
				auto buffer = std::unique_ptr<IsoCopyEntry[]>(new (std::nothrow) IsoCopyEntry[next]);
				if (!buffer) return false;
				if (count) std::move(storage.get(), storage.get() + count, buffer.get());
				storage = std::move(buffer);
				capacity = next;
				return true;
			}

		public:
			IsoEntryList() = default;
			IsoEntryList(const IsoEntryList&) = delete;
			IsoEntryList& operator=(const IsoEntryList&) = delete;

			[[nodiscard]] bool append(IsoCopyEntry entry) {
				if (!entry || (count == capacity && !grow())) return false;
				storage[count++] = std::move(entry);
				return true;
			}

			std::span<const IsoCopyEntry> view() const { return {storage.get(), count}; }
		};

		/// Walk a mounted, read-only ISO. Discard both lists if traversal fails.
		bool enumerateIsoEntries(std::string_view root, IsoType type, std::string_view fat,
			std::string_view ntfs, IsoEntryList& payload, IsoEntryList& esp,
			std::uint64_t& total, bool (*cancelled)());

	} // namespace write2usb_detail

	namespace windowsWriter_engine::copy {

		inline constexpr std::size_t kBufferSize       = 4 * 1024 * 1024;
		inline constexpr std::size_t kFatBufferSize    = 4 * 1024 * 1024;
		inline constexpr std::size_t kBufferedSyncSize = 4 * 1024 * 1024;
		inline constexpr std::size_t kBufferAlign      = 4096;

		/// Checked storage for checksums in file-copy order.
		class CopyChecksums {
			std::unique_ptr<std::uint64_t[]> storage;
			std::size_t count = 0;
		public:
			bool reset(std::size_t capacity) {
				count = 0;
				storage.reset();
				if (!capacity) return true;
				if (capacity > std::numeric_limits<std::ptrdiff_t>::max() / sizeof(std::uint64_t)) return false;
				storage.reset(new (std::nothrow) std::uint64_t[capacity]);
				return bool(storage);
			}
			void append(std::uint64_t value) { storage[count++] = value; }
			std::size_t size() const { return count; }
			bool empty() const { return count == 0; }
			std::uint64_t operator[](std::size_t index) const { return storage[index]; }
			std::span<const std::uint64_t> view() const { return {storage.get(), count}; }
		};

		/**
		 * @brief Optional checksum, write mode and cancellation inputs.
		 */
		struct CopyOptions {
			CopyChecksums* checksums = nullptr;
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
		bool processEntries(std::span<const write2usb_detail::IsoCopyEntry> entries,
			write2usb_detail::IsoType isoType,
			const std::string& ntfsMnt,
			std::size_t bufferSize,
			char* buf,
			std::atomic<std::uint64_t>& totalAccumulator,
			const CopyOptions& options = {});

	} // namespace windowsWriter_engine::copy

}
