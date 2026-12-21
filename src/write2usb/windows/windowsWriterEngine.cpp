// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file windowsWriterEngine.cpp
 * @brief File copying and writeback for Windows installation media.
 *
 * The copy loop overlaps source reads with destination writes. Alignment
 * padding is removed from the destination before a file is finalized.
 */

// Copies files to prepared Windows USB filesystems using buffered or direct I/O.

module isocmd.write2usb.windows.windowsWriterEngine;

import std;
import isocmd.platform.joiningThread;
import isocmd.platform.posix;
import isocmd.write2usb.writer.checksum;
import isocmd.write2usb.state.writeState;
import isocmd.write2usb.writer.alignedBuffer;


namespace windowsWriter_engine::copy {

	using IsoType = write2usb_detail::IsoType;
	using IsoCopyEntry = write2usb_detail::IsoCopyEntry;

	namespace {

		struct CopyCancellation {
			const std::stop_token& token;
			std::atomic<bool>* observed;

			/**
			 * @brief Report whether cancellation has been requested for this transfer.
			 */
			bool requested() const noexcept { return observeUsbWriteCancellation(token, observed); }
		};

		constexpr std::uint64_t kFatMaxFileSize = 0xffffffffULL;

		/** @brief Return a failed copy result with its system error. */
		bool copyError(int code) {

			posix::error() = code;
			return false;

		}


		/**
		 * @brief Use the reported DIO alignment, independently of libc's statx
		 *        definition, with a conservative 4 KiB minimum and fallback.
		 *        Some drivers do not report alignment for resident files.
		 */
		std::size_t directAlignment(int fd) {

			constexpr unsigned kStatxDioAlign = 0x00002000U;

			// Linux statx UAPI: fixed 256-byte layout, including reserved fields.
			struct alignas(8) StatxDio {
				std::uint32_t mask;
				std::uint8_t reserved1[148];
				std::uint32_t memAlign;
				std::uint32_t offsetAlign;
				std::uint8_t reserved2[96];
			};

			static_assert(sizeof(StatxDio) == 256);
			static_assert(__builtin_offsetof(StatxDio, mask) == 0);
			static_assert(__builtin_offsetof(StatxDio, memAlign) == 152);
			static_assert(__builtin_offsetof(StatxDio, offsetAlign) == 156);

			StatxDio info{};
			if (posix::syscall(posix::kSYS_statx, fd, "", posix::kAT_EMPTY_PATH | posix::kAT_STATX_DONT_SYNC,
					kStatxDioAlign, &info) == 0 && (info.mask & kStatxDioAlign)) {
				return std::max({
					kBufferAlign,
					static_cast<std::size_t>(info.memAlign),
					static_cast<std::size_t>(info.offsetAlign)
				});
			}

			return kBufferAlign;

		}

		/**
		 * @brief Retry interrupted truncation both for exact tails and failed copies.
		 */
		bool truncateFile(int fd, std::uint64_t size) {

			int result;
			do {
				result = posix::ftruncate(fd, static_cast<posix::off_t>(size));
			} while (result < 0 && posix::error() == posix::kEINTR);
			return result == 0;

		}

		/**
		 * @brief Select a chunk that can be aligned without crossing the FAT32 size limit.
		 */
		std::size_t logicalChunkSize(std::uint64_t offset, std::uint64_t fileSize,
			std::size_t capacity, std::size_t alignment, bool toNtfs) {

			const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(fileSize - offset, capacity));
			const auto limit = kFatMaxFileSize & ~static_cast<std::uint64_t>(alignment - 1);
			if (!toNtfs && offset + count > limit && count >= alignment)
				return count - count % alignment;
			return count;

		}

		/**
		 * @brief Remove final padding and drain any dirty FAT32 tail page.
		 */
		bool finishDirectFile(int fd, std::uint64_t fileSize, std::size_t alignment, bool toNtfs,
			const CopyCancellation& cancelToken) {

			const auto tail = fileSize % alignment;
			if (!tail) return true;
			if (!truncateFile(fd, fileSize)) return false;
			if (toNtfs) return true;
			if (cancelToken.requested()) return false;

			int result;
			do {
				result = posix::sync_file_range(fd, static_cast<posix::off_t>(fileSize - tail),
					static_cast<posix::off_t>(tail),
					posix::kSYNC_FILE_RANGE_WAIT_BEFORE | posix::kSYNC_FILE_RANGE_WRITE | posix::kSYNC_FILE_RANGE_WAIT_AFTER);
			} while (result < 0 && posix::error() == posix::kEINTR && !cancelToken.requested());
			return result == 0;

		}

		/**
		 * @brief A rolling 4 MiB writeback window shared across buffered files.
		 */
		class BufferedWriteback {
		public:
			/**
			 * @brief Track pending buffered writes across file transfers.
			 */
			explicit BufferedWriteback(const CopyCancellation& token) : cancelToken(token) {}

			/**
			 * @brief Disallow copy construction of this BufferedWriteback instance.
			 */
			BufferedWriteback(const BufferedWriteback&) = delete;

			/**
			 * @brief Disallow copy assignment of this BufferedWriteback instance.
			 */
			BufferedWriteback& operator=(const BufferedWriteback&) = delete;

			/**
			 * @brief Release resources owned by the buffered writeback tracker.
			 */
			~BufferedWriteback() {

				if (fd_ >= 0) posix::close(fd_);

			}

			/**
			 * @brief Submit full ranges and the final nonempty tail of a completed file.
			 */
			bool pace(int fd, std::uint64_t end, std::uint64_t fileSize,
				std::uint64_t& offset) {

				while (end - offset >= kBufferedSyncSize || (end == fileSize && end > offset)) {
					const auto len = std::min<std::uint64_t>(end - offset, kBufferedSyncSize);
					if (!submit(fd, offset, len)) return false;
					offset += len;
				}
				return true;

			}

		private:
			static constexpr unsigned waitFlags = posix::kSYNC_FILE_RANGE_WAIT_BEFORE |
				posix::kSYNC_FILE_RANGE_WRITE | posix::kSYNC_FILE_RANGE_WAIT_AFTER;

			/**
			 * @brief Request synchronization of a buffered file range.
			 */
			bool syncRange(int fd, std::uint64_t off, std::uint64_t len, unsigned flags) {

				for (;;) {
					if (cancelToken.requested()) return copyError(posix::kECANCELED);
					if (posix::sync_file_range(fd, static_cast<posix::off_t>(off),
							static_cast<posix::off_t>(len), flags) == 0) return true;
					if (posix::error() != posix::kEINTR) return false;
				}

			}

			/**
			 * @brief Start the new range before waiting for the preceding range.
			 *  Keep one descriptor alive across file boundaries. Never drain on
			 *  destruction: cancellation must not introduce another explicit wait.
			 */
			bool submit(int fd, std::uint64_t off, std::uint64_t len) {

				const int held = posix::fcntl(fd, posix::kF_DUPFD_CLOEXEC, 0);
				if (held < 0) return false;

				if (!syncRange(held, off, len, posix::kSYNC_FILE_RANGE_WRITE) ||
					(fd_ >= 0 && !syncRange(fd_, off_, len_, waitFlags))) {
					const int saved = posix::error();
					posix::close(held);
					posix::error() = saved;
					return false;
				}

				if (fd_ >= 0) posix::close(fd_);
				fd_ = held;
				off_ = off;
				len_ = len;
				return true;

			}

			const CopyCancellation& cancelToken;
			int fd_ = -1;
			std::uint64_t off_ = 0, len_ = 0;
		};

		struct CopyContext {
			int fd_in;
			int fd_out;
			std::uint64_t fileSize;
			bool toNtfs;
			std::size_t bufferSize;
			std::size_t alignment; // 1 for buffered I/O; otherwise the direct I/O alignment.
			std::atomic<std::uint64_t>& totalAccumulator;
			usb_verify::Checksum64* checksum;
			BufferedWriteback* writeback; // Null for direct I/O.
			const CopyCancellation& cancelToken;
		};

		struct CopyBuffers {
			char* primary;
			char* spare = nullptr;
		};

		struct CopyChunk {
			char* buf;
			std::uint64_t offset = 0;
			std::size_t logicalLen = 0;
			std::size_t writeLen = 0;
			bool exactTail = false;
		};

		/**
		 * @brief Read and hash logical bytes in source order; pad only for direct I/O.
		 */
		bool prepareChunk(const CopyContext& ctx, CopyChunk& chunk) {

			chunk.logicalLen = logicalChunkSize(chunk.offset, ctx.fileSize, ctx.bufferSize, ctx.alignment, ctx.toNtfs);
			// At the FAT32 limit, padding would exceed the maximum file size.
			chunk.exactTail = !ctx.toNtfs && chunk.offset + chunk.logicalLen >
				(kFatMaxFileSize & ~static_cast<std::uint64_t>(ctx.alignment - 1));

			const posix::ssize_t n = usb_io::readChunk(ctx.fd_in, chunk.buf, chunk.logicalLen,
				[&] { return ctx.cancelToken.requested(); });
			if (n < 0) return false;
			if (static_cast<std::size_t>(n) != chunk.logicalLen) return copyError(posix::kEIO);

			if (ctx.checksum) ctx.checksum->update(chunk.buf, chunk.logicalLen);
			const auto remainder = chunk.logicalLen % ctx.alignment;
			chunk.writeLen = remainder && !chunk.exactTail
				? chunk.logicalLen + ctx.alignment - remainder : chunk.logicalLen;
			if (chunk.writeLen != chunk.logicalLen)
				std::fill_n(chunk.buf + chunk.logicalLen, chunk.writeLen - chunk.logicalLen, char{0});
			return true;

		}

		/**
		 * @brief One reader thread per multi-chunk file, with at most one outstanding read.
		 *  The semaphore handoffs transfer ownership of the spare buffer. On any
		 *  exit, drain the outstanding read and join before closing either descriptor.
		 */
		class ChunkReader {
		public:
			/**
			 * @brief Prepare the asynchronous reader for the Windows copy pipeline.
			 */
			explicit ChunkReader(const CopyContext& ctx) : ctx_(ctx) {}

			int start() {
				return worker_.start([this] {
					for (;;) {
						request_.acquire();
						if (!chunk_) return;
						success_ = prepareChunk(ctx_, *chunk_);
						error_ = posix::error();
						ready_.release();
					}
				});
			}

			/**
			 * @brief Stop the reader and join its worker before releasing the buffers.
			 */
			~ChunkReader() {

				const int saved = posix::error();
				if (pending_) ready_.acquire();
				chunk_ = nullptr;
				request_.release();
				worker_.join();
				posix::error() = saved;

			}

			/**
			 * @brief Submit the next transfer request to the background I/O worker.
			 */
			void submit(CopyChunk& chunk) {

				chunk_ = &chunk;
				pending_ = true;
				request_.release();

			}

			/**
			 * @brief Wait for the submitted read and report whether it succeeded.
			 */
			bool wait() {

				ready_.acquire();
				pending_ = false;
				if (!success_) posix::error() = error_;
				return success_;

			}

		private:
			const CopyContext& ctx_;
			std::binary_semaphore request_{0}, ready_{0};
			CopyChunk* chunk_ = nullptr;
			bool pending_ = false;
			bool success_ = false;
			int error_ = 0;
			posix::JoiningThread worker_;
		};

		/** @brief Account for newly written payload bytes, excluding padding. */
		void recordProgress(const CopyContext& ctx, std::uint64_t& copied, std::size_t delta) {

			if (!delta) return;
			copied += delta;
			ctx.totalAccumulator.fetch_add(delta);

		}

		/**
		 * @brief Grow only the current FAT32 chunk, never the prefetched one.
		 */
		bool writePreparedChunk(const CopyContext& ctx, const CopyChunk& chunk,
			std::uint64_t& bytesCopiedTotal) {

			if (ctx.cancelToken.requested()) return false;
			if (ctx.alignment > 1 && !ctx.toNtfs && !chunk.exactTail &&
				!truncateFile(ctx.fd_out, chunk.offset + chunk.writeLen))
				return false;

			auto writeAt = [&](std::size_t done, std::size_t count) {
				return posix::pwrite(ctx.fd_out, chunk.buf + done, count,
					static_cast<posix::off_t>(chunk.offset + done));
			};
			auto advance = [&](std::size_t done, std::size_t previous) {
				const auto delta = std::min(done, chunk.logicalLen) - std::min(previous, chunk.logicalLen);
				recordProgress(ctx, bytesCopiedTotal, delta);
			};
			// Positional writes need no seek when restarting a chunk.
			return usb_io::writeChunk(chunk.writeLen, ctx.alignment, writeAt, advance,
				[] { return true; }, [&] { return ctx.cancelToken.requested(); });

		}

		/**
		 * @brief Overlap one source chunk with one destination write; keep writes ordered.
		 */
		bool copyPreparedChunks(const CopyContext& ctx, CopyChunk& current, CopyChunk& next,
			ChunkReader* reader, std::uint64_t& bytesCopiedTotal) {

			std::uint64_t rangeOffset = 0;
			for (;;) {
				if (ctx.cancelToken.requested()) return false;
				const auto nextOffset = current.offset + current.logicalLen;
				const bool hasNext = nextOffset < ctx.fileSize;
				if (hasNext) {
					next.offset = nextOffset;
					reader->submit(next);
				}

				if (!writePreparedChunk(ctx, current, bytesCopiedTotal)) return false;
				if (ctx.writeback && !ctx.writeback->pace(ctx.fd_out, nextOffset, ctx.fileSize, rangeOffset))
					return false;
				if (!hasNext) return true;
				if (!reader->wait()) return false;
				std::swap(current, next);
			}

		}

		/**
		 * @brief Prepare the first chunk and start a worker only for multi-chunk files.
		 */
		bool copyFileChunks(const CopyContext& ctx, const CopyBuffers& buffers) {

			if (ctx.cancelToken.requested()) return false;
			if (ctx.fileSize == 0) return true;

			std::uint64_t bytesCopiedTotal = 0;
			CopyChunk current{buffers.primary}, next{buffers.spare};
			if (!prepareChunk(ctx, current)) return false;

			std::optional<ChunkReader> reader;
			if (buffers.spare) {
				const int error = reader.emplace(ctx).start();
				if (error) return copyError(error);
			}

			if (!copyPreparedChunks(ctx, current, next, reader ? &*reader : nullptr, bytesCopiedTotal))
				return false;

			reader.reset();
			if (ctx.cancelToken.requested() || bytesCopiedTotal != ctx.fileSize) return false;

			return ctx.alignment == 1 ||
				finishDirectFile(ctx.fd_out, ctx.fileSize, ctx.alignment, ctx.toNtfs, ctx.cancelToken);

		}

		/**
		 * @brief Validate the buffer geometry and the padded destination size.
		 */
		bool validCopyGeometry(const CopyContext& ctx, const char* buf, std::uint64_t padding) {

			const auto maxOffset = static_cast<std::uint64_t>(std::numeric_limits<posix::off_t>::max());
			if (ctx.bufferSize == 0 || !std::has_single_bit(ctx.alignment) ||
				ctx.bufferSize % ctx.alignment != 0 || ctx.fileSize > maxOffset - padding || !buf) {
				return copyError(posix::kEINVAL);
			}
			return true;

		}

		/**
		 * @brief Allocate a replacement only when the supplied buffer is unaligned.
		 */
		bool preparePrimaryBuffer(const CopyContext& ctx, CopyBuffers& buffers,
			std::optional<AlignedBuffer>& scratch) {

			if (reinterpret_cast<std::uintptr_t>(buffers.primary) % ctx.alignment != 0) {
				scratch.emplace(ctx.bufferSize, ctx.alignment);
				buffers.primary = scratch->data;
			}
			if (!buffers.primary) return copyError(posix::kENOMEM);
			return true;

		}

		/**
		 * @brief Lazily allocate the second buffer and reuse it for subsequent large files.
		 */
		bool prepareSpareBuffer(const CopyContext& ctx, CopyBuffers& buffers,
			std::optional<AlignedBuffer>& spareStorage) {

			if (ctx.fileSize <= logicalChunkSize(0, ctx.fileSize, ctx.bufferSize, ctx.alignment, ctx.toNtfs))
				return true;

			if (!spareStorage || !spareStorage->data || spareStorage->size < ctx.bufferSize ||
				reinterpret_cast<std::uintptr_t>(spareStorage->data) % ctx.alignment != 0)
				spareStorage.emplace(ctx.bufferSize, std::max(ctx.alignment, kBufferAlign));
			buffers.spare = spareStorage->data;
			if (!buffers.spare) return copyError(posix::kENOMEM);
			return true;

		}

		/**
		 * @brief Prepare the buffers and direct-mode NTFS preallocation before copying.
		 */
		bool copyOpenedFile(const CopyContext& ctx, char* buf,
			std::optional<AlignedBuffer>& spareStorage) {

			if (!ctx.toNtfs && ctx.fileSize > kFatMaxFileSize) return copyError(posix::kEFBIG);
			const auto padding = (ctx.alignment - ctx.fileSize % ctx.alignment) % ctx.alignment;
			if (!validCopyGeometry(ctx, buf, padding)) return false;

			CopyBuffers buffers{buf};
			std::optional<AlignedBuffer> scratch;
			if (!preparePrimaryBuffer(ctx, buffers, scratch)) return false;
			if (ctx.cancelToken.requested()) return false;
			if (!prepareSpareBuffer(ctx, buffers, spareStorage)) return false;
			if (ctx.cancelToken.requested()) return false;

			if (ctx.alignment > 1 && ctx.toNtfs && ctx.fileSize > 0)
				posix::posix_fallocate(ctx.fd_out, 0, static_cast<posix::off_t>(ctx.fileSize + padding));

			return copyFileChunks(ctx, buffers);

		}

		/**
		 * @brief Buffered mode (default) writes exact logical bytes with rolling 4 MiB
		 *        writeback pacing. Direct mode uses O_DIRECT on both filesystems,
		 *        with NTFS preallocation and incremental FAT32 growth.
		 *        The caller's final syncfs flushes data and metadata in both modes.
		 */
		bool copyFileWithProgress(const IsoCopyEntry& entry, bool toNtfs, BufferedWriteback* writeback,
			std::size_t bufferSize, char* buf,
			std::optional<AlignedBuffer>& spareStorage,
			std::atomic<std::uint64_t>& totalAccumulator,
			std::uint64_t* expectedChecksum,
			const CopyCancellation& cancelToken) {

			if (cancelToken.requested()) return false;

			const int fd_in = posix::open(entry.src.get(), posix::kO_RDONLY | posix::kO_CLOEXEC);
			if (fd_in < 0) return false;

			posix::posix_fadvise(fd_in, 0, 0, posix::kPOSIX_FADV_SEQUENTIAL);
			if (cancelToken.requested()) { posix::close(fd_in); return false; }

			const int fd_out = posix::open(entry.dst.get(),
				posix::kO_WRONLY | posix::kO_CREAT | posix::kO_TRUNC | posix::kO_CLOEXEC | (writeback ? 0 : posix::kO_DIRECT), 0644);

			if (fd_out < 0) {
				posix::close(fd_in);
				return false;
			}

			usb_verify::Checksum64 checksum;
			const CopyContext ctx{fd_in, fd_out, entry.size, toNtfs, bufferSize,
				writeback ? 1 : directAlignment(fd_out), totalAccumulator,
				expectedChecksum ? &checksum : nullptr, writeback, cancelToken};
			bool success = copyOpenedFile(ctx, buf, spareStorage);

			if (!success || cancelToken.requested()) {
				// Discard incomplete file data and release preallocation.
				// A cleanup error must not turn a failed copy into success.
				static_cast<void>(truncateFile(fd_out, 0));
				success = false;
			}

			posix::posix_fadvise(fd_in, 0, 0, posix::kPOSIX_FADV_DONTNEED);
			posix::close(fd_in);
			if (posix::close(fd_out) != 0) success = false;

			if (success && expectedChecksum) *expectedChecksum = checksum.value;
			return success && !cancelToken.requested();

		}

		// Create a directory or accept an existing directory (including a symlink to one).
		bool ensureDirectory(const char* path) {
			if (posix::mkdir(path, 0777) == 0) return true;
			if (posix::error() != posix::kEEXIST) return false;
			posix::Stat info{};
			return posix::stat(path, &info) == 0 && posix::isDirectory(info.st_mode);
		}

		bool createDirectoryTree(char* path, const CopyCancellation& cancellation) {
			posix::Stat info{};
			if (posix::stat(path, &info) == 0) return posix::isDirectory(info.st_mode);
			if (posix::error() != posix::kENOENT) return false;
			for (char* p = path + 1; *p; ++p) {
				if (*p != '/' || p[-1] == '/') continue;
				if (cancellation.requested()) return false;
				*p = 0;
				const bool ok = ensureDirectory(path);
				*p = '/';
				if (!ok) return false;
			}
			return ensureDirectory(path);
		}

		/** @brief Deduplicate borrowed directory paths and create them with checked scratch storage. */
		bool prepareDirectories(std::span<const IsoCopyEntry> entries, const CopyCancellation& cancellation) {
			if (entries.empty()) return true;
			if (entries.size() > std::numeric_limits<std::ptrdiff_t>::max() / sizeof(std::string_view))
				return copyError(posix::kENOMEM);
			auto directories = std::unique_ptr<std::string_view[]>(new (std::nothrow) std::string_view[entries.size()]);
			if (!directories) return copyError(posix::kENOMEM);
			std::size_t count = 0, longest = 0;
			for (const auto& entry : entries) {
				if (!entry || cancellation.requested()) return false;
				std::string_view dir(entry.dst.get());
				if (!entry.isDir) {
					const auto slash = dir.rfind('/');
					dir = slash == dir.npos ? std::string_view{} : dir.substr(0, std::max<std::size_t>(1, slash));
				}
				if (dir.empty()) continue;
				directories[count++] = dir;
				longest = std::max(longest, dir.size());
			}
			if (!count) return true;
			auto scratch = std::unique_ptr<char[]>(new (std::nothrow) char[longest + 1]);
			if (!scratch) return copyError(posix::kENOMEM);
			std::sort(directories.get(), directories.get() + count);
			const auto end = std::unique(directories.get(), directories.get() + count);
			for (auto it = directories.get(); it != end; ++it) {
				if (cancellation.requested()) return false;
				it->copy(scratch.get(), it->size());
				scratch[it->size()] = 0;
				if (!createDirectoryTree(scratch.get(), cancellation)) return false;
			}
			return true;
		}

		/// Require a path separator so a sibling with the same prefix cannot match.
		bool isNtfsDestination(const IsoCopyEntry& entry, IsoType isoType, std::string_view mount) {
			if (isoType != IsoType::WindowsInstall || mount.empty()) return false;
			const std::string_view path(entry.dst.get());
			return path.size() > mount.size() && path.starts_with(mount) && path[mount.size()] == '/';
		}

	} // namespace

	/**
	 * @brief Creates all required directories and copies the entry list.
	 *
	 * Collects and deduplicates directory paths before creating them,
	 * avoiding redundant directory creation when processing multiple files.
	 * Files are copied only after all required directories exist.
	 *
	 * @return true if all entries were processed successfully.
	 */
	bool processEntries(std::span<const IsoCopyEntry> entries,
		IsoType isoType,
		const std::string& ntfsMnt,
		std::size_t bufferSize,
		char* buf,
		std::atomic<std::uint64_t>& totalAccumulator,
		const CopyOptions& options) {

		const auto [checksums, buffered, cancelToken, cancelObserved] = options;

		const CopyCancellation cancellation{cancelToken, cancelObserved};

		if (checksums && !checksums->reset(entries.size())) return copyError(posix::kENOMEM);

		if (cancellation.requested() || !prepareDirectories(entries, cancellation)) return false;

		// All parent directories now exist. Copy files only.
		std::optional<AlignedBuffer> spareStorage;
		BufferedWriteback writeback(cancellation);
		for (const auto& e : entries) {
			if (cancellation.requested()) return false;

			if (e.isDir) continue;

			const bool toNtfs = isNtfsDestination(e, isoType, ntfsMnt);

			std::uint64_t checksum = 0;
			if (!copyFileWithProgress(
					e, toNtfs, buffered ? &writeback : nullptr,
					bufferSize, buf, spareStorage, totalAccumulator,
					checksums ? &checksum : nullptr, cancellation)) {
				return false;
			}
			if (checksums) checksums->append(checksum);
		}

		return true;

	}

} // namespace windowsWriter_engine::copy
