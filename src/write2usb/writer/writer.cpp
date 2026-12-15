// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file writer.cpp
 * @brief Raw ISO streaming to USB devices and optional checksum verification.
 *
 * The reader and writer exchange aligned buffers. Progress and verification
 * track the logical image bytes separately from direct I/O padding.
 */

// Writes raw ISO images to USB devices and dispatches Windows media to the filesystem-based writer.

module isocmd.write2usb.writer.writer;

import std;
import isocmd.platform.posix;
import isocmd.write2usb.util.alignedBuffer;
import isocmd.write2usb.util.telemetry;
import isocmd.write2usb.util.checksum;
import isocmd.write2usb.util.writeState;
import isocmd.write2usb.util.isoDetection;
import isocmd.write2usb.windows.windowsWriter;
import isocmd.write2usb.device.deviceDiscovery;
import isocmd.write2usb.util.formatting;

namespace {

	// ===========================================================================
	// Write pipeline
	// ===========================================================================

	//---- io: descriptors, sector size, buffers, ISO preparation --
	namespace io {

		/**
		 * @brief Target size of each I/O buffer (rounded down to a sector multiple at use).
		 */
		constexpr std::size_t kDesiredBuffer  = 4 * 1024 * 1024;

		/**
		 * @brief Upper bound for a single device write(); keeps progress/cancel granularity fine.
		 */
		constexpr std::size_t kMaxWriteChunk  = 4 * 1024 * 1024;

		/**
		 * @brief Number of circulating buffers (double buffering).
		 */
		constexpr int    kNumBuffers     = 2;

		/**
		 * @brief Maximum aligned restarts after anomalous short direct writes, per write chunk.
		 */
		constexpr unsigned kMaxDirectWriteRestarts = 8;
		static_assert(kMaxWriteChunk <= kDesiredBuffer,
			"write chunk larger than the buffer is pointless");

		/**
		 * @brief Pool of sector-aligned buffers. AlignedBuffer owns its allocation and cannot be
		 * moved,
		 * so the pool holds unique_ptrs.
		 */
		using IsoBufferPool = std::vector<std::unique_ptr<AlignedBuffer>>;

		/**
		 * @brief Owns an open file descriptor and closes it automatically on scope exit.
		 */
		struct FdGuard {
			int fd;

			/**
			 * @brief Take responsibility for closing the supplied file descriptor.
			 */
			explicit FdGuard(int f) : fd(f) {}

			/**
			 * @brief Close the descriptor if ownership has not been released.
			 */
			~FdGuard() {

				if (fd != -1) posix::close(fd);

			}

			/**
			 * @brief Disallow copy construction of this FdGuard instance.
			 */
			FdGuard(const FdGuard&)            = delete;

			/**
			 * @brief Disallow copy assignment of this FdGuard instance.
			 */
			FdGuard& operator=(const FdGuard&) = delete;
		};

		/**
		 * @brief Determines the alignment required for raw direct I/O.
		 *
		 * Direct I/O bypasses the page cache and requires aligned buffers and offsets.
		 * Use the larger of the logical and physical sector sizes; if BLKPBSZGET
		 * fails, use the logical size alone. Return false if that size is unavailable.
		 */
		bool queryEffectiveSectorSize(int devFd, int& sectorSize) {

			int logical  = 0;
			int physical = 0;

			if (posix::ioctl(devFd, posix::kBLKSSZGET, &logical) < 0 || logical <= 0) return false;
			if (posix::ioctl(devFd, posix::kBLKPBSZGET, &physical) < 0 || physical <= 0)
				physical = logical;

			sectorSize = std::max(logical, physical);
			return true;

		}

		/**
		 * @brief Allocates kNumBuffers sector-aligned buffers into @p out.
		 *
		 * @par Utility
		 * Direct writes also need the data to sit in memory at a specially aligned
		 * address, which ordinary memory allocation does not promise. This prepares
		 * those memory areas ("buffers"). There are two, so one can be filled from the
		 * ISO while the other is being written to the drive.
		 *
		 * @param out        Pool to fill (appended to).
		 * @param sectorSize Alignment of every buffer, in bytes.
		 * @param bufferSize Size of every buffer, in bytes (multiple of sectorSize).
		 * @return true if all buffers were allocated; false on the first failure.
		 */
		bool allocateAlignedBuffers(IsoBufferPool& out, int sectorSize, std::size_t bufferSize) {

			for (int i = 0; i < kNumBuffers; ++i) {
				auto buf = std::make_unique<AlignedBuffer>(bufferSize, static_cast<std::size_t>(sectorSize));
				if (!buf->ok()) return false;
				out.push_back(std::move(buf));
			}
			return true;

		}

		/**
		 * @brief Validates the ISO, rewinds it, and fetches its stat info.
		 *
		 * @par Utility
		 * Gathers the checks that must pass before any copying starts: the file is a
		 * real disc image, it will be read from its beginning, and its size is known.
		 * The caller handles one failure instead of three.
		 *
		 * @param isoFd      Open, readable ISO descriptor.
		 * @param[out] sb    Receives fstat() data on success.
		 * @return true if the image is a valid ISO 9660/UDF image, the offset was
		 *         reset to 0 and fstat succeeded.
		 */
		bool prepareIso(int isoFd, posix::Stat& sb) {

			return iso_detect::hasIso9660OrUdfDescriptor(isoFd)
				&& posix::lseek(isoFd, 0, posix::kSEEK_SET) != -1
				&& posix::fstat(isoFd, &sb) != -1;

		}

	} // namespace io

	//---- progress: failure flag and speed estimation -------------
	namespace progress {

		/**
		 * @brief Clock used for all progress and speed timing.
		 */
		using Clock = std::chrono::high_resolution_clock;

		/**
		 * @brief Flags one operation as failed.
		 *
		 * @par Utility
		 * When something goes wrong, two things must always happen: the progress
		 * display is told this job failed, and the function reports failure. Doing both
		 * in one place keeps every error path consistent.
		 *
		 * @param progressData Progress array shared with the UI.
		 * @param index        Slot belonging to this operation.
		 * @return Always false, so callers can write `return markFailed(...)`.
		 */
		bool markFailed(std::vector<ProgressInfo>& progressData, std::size_t index) {

			progressData[index].failed.store(true);
			return false;

		}

	} // namespace progress

	//---- stream: the threaded ISO -> device transfer -------------
	namespace stream {

		using progress::Clock;
		using io::IsoBufferPool;

		/**
		 * @brief Logical sizes and direct-I/O geometry for a raw ISO transfer.
		 */
		struct StreamGeometry {
			std::uint64_t fileSize, paddedSize;
			std::size_t bufferSize, writeChunk, sectorSize;
		};

		/**
		 * @brief Streams an ISO to a block device using double buffering.
		 *
		 * A reader thread fills aligned buffers from the ISO (zero-padding the tail);
		 * the calling thread writes them to the device with O_DIRECT; a monitor
		 * thread publishes progress and speed. Buffers circulate between an "empty"
		 * and a "full" queue. Single use: construct, call run() once.
		 */
		class IsoStreamer {
		public:
			/**
			 * @brief Bind the source image, destination device, buffers and progress slot.
			 *
			 * @param isoFd         ISO descriptor, positioned at offset 0 (not owned).
			 * @param devFd         Block device opened with O_DIRECT (not owned).
			 * @param geometry      Logical sizes, buffer sizes and direct-I/O alignment.
			 * @param buffers       Pre-allocated aligned buffers; they must outlive the streamer.
			 * @param progressData  Progress array shared with the UI.
			 * @param progressIndex Slot of this operation in @p progressData.
			 */
			IsoStreamer(int isoFd, int devFd, const StreamGeometry& geometry,
				IsoBufferPool& buffers,
				std::vector<ProgressInfo>& progressData, std::size_t progressIndex)
				: isoFd_(isoFd), devFd_(devFd), fileSize_(geometry.fileSize), paddedSize_(geometry.paddedSize),
				  bufferSize_(geometry.bufferSize), writeChunk_(geometry.writeChunk), sectorSize_(geometry.sectorSize),
				  progressData_(progressData), progressIndex_(progressIndex),
				  verify_(progressData[progressIndex].verifyRequested),
				  verifyBuffer_(buffers.front()->data) {

				for (auto& b : buffers)
					emptyQ_.push_back({b->data, 0});

			}

			/**
			 * @brief Runs the transfer to completion, failure or cancellation.
			 *
			 * Starts the helper threads, writes on the calling thread, joins the
			 * helpers, then (on success) drops the ISO from the page cache and
			 * fsync()s the device.
			 *
			 * @return true if every byte was written and flushed; false on read
			 *         failure, I/O failure, fsync failure or cancellation.
			 */
			bool run() {

				startTime_ = Clock::now();

				try {
					monitorThread_ = std::thread([this] { monitorLoop(); });
					readerThread_  = std::thread([this] { readerLoop(); });
					pumpToDevice();
				} catch (...) {
					shutdownThreads();
					return markFailed();
				}

				shutdownThreads();

				if (readFailed_ || ioFailed_) return markFailed();

				posix::posix_fadvise(isoFd_, 0, 0, posix::kPOSIX_FADV_DONTNEED);

				while (!aborted()) {
					if (posix::fsync(devFd_) == 0) return finishIfComplete();
					if (posix::error() == posix::kEINTR) continue;
					return markFailed();
				}

				return false;

			}

		private:
			/**
			 * @brief A buffer handed between the reader and the writer.
			 */
			struct Chunk {
				/**
				 * @brief Aligned buffer start.
				 */
				char*  buf;

				/**
				 * @brief Valid bytes; 0 == end-of-stream sentinel.
				 */
				std::size_t len;
			};

			/**
			 * @brief Checks the latched batch cancellation and global UI flag.
			 *
			 * @par Utility
			 * The user can press cancel at any moment. This is the one way every part of
			 * the copy asks "should I stop?".
			 *
			 * @return true if cancellation has been requested for this write.
			 */
			bool isCancelled() const {

				auto& row = progressData_[progressIndex_];
				return observeUsbWriteCancellation(row.cancelToken, &row.cancelObserved);

			}

			/**
			 * @brief Tells whether the transfer was stopped on purpose.
			 *
			 * @par Utility
			 * It tells "stopped on purpose" apart from "something went wrong". A cancelled
			 * copy should not be shown as an error and does not need the final flush.
			 *
			 * @return true if this streamer stopped, or the user cancelled.
			 */
			bool aborted() const { return cancelled_ || isCancelled(); }

			/**
			 * @brief Flags this operation as failed.
			 *
			 * @par Utility
			 * A shortcut for telling the progress display that this copy failed.
			 *
			 * @return Always false.
			 */
			bool markFailed() { return progress::markFailed(progressData_, progressIndex_); }

			// ---- lifecycle -------------------------------------------------------

			/**
			 * @brief Stops and joins the reader and monitor threads.
			 *
			 * Idempotent. The condition variables are notified so neither thread
			 * stays blocked.
			 *
			 * @par Utility
			 * The copy uses two helper workers, one reading the ISO and one reporting
			 * progress. They must always be stopped and waited for, even after an error,
			 * otherwise the program could crash or hang.
			 */
			void shutdownThreads() {

				{
					std::lock_guard<std::mutex> lk(qMutex_);
					stopReader_ = true;
				}
				qCv_.notify_all();
				if (readerThread_.joinable()) readerThread_.join();

				{
					std::lock_guard<std::mutex> lk(monMutex_);
					monitoringActive_.store(false);
				}
				monCv_.notify_all();
				if (monitorThread_.joinable()) monitorThread_.join();

			}

			/**
			 * @brief Publishes the final result if the whole image was written.
			 *
			 * Stores the average speed, sets progress to 100 and marks completion.
			 *
			 * @par Utility
			 * It makes sure "100 %" and "done" are shown only when every byte has really
			 * been written and the copy was not cancelled.
			 *
			 * @return true if the transfer completed; false if aborted or incomplete.
			 */
			bool finishIfComplete() {

				if (localBytesWritten_ < paddedSize_) return false;

				auto& info = progressData_[progressIndex_];
				// The complete image was written and fsynced independently of readback.
				info.writeCompleted.store(true);
				if (verify_ && aborted()) return false;

				const auto totalElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
					Clock::now() - startTime_);
				const double seconds  = totalElapsed.count() / 1000.0;
				const double avgSpeed = seconds > 0.0
					? (static_cast<double>(fileSize_) / (1024.0 * 1024.0)) / seconds
					: 0.0;

				info.speed.store(avgSpeed);
				info.bytesWritten.store(directBytesWritten_.load());
				if (verify_) {
					usb_verify::ReadbackProgress readback(info, paddedSize_);
					std::uint64_t actual = 0;
					if (posix::lseek(devFd_, 0, posix::kSEEK_SET) != 0 ||
						!usb_verify::readChecksum(devFd_, paddedSize_, verifyBuffer_, bufferSize_,
							sectorSize_, readback, actual) || actual != checksum_.value) {
						if (!info.cancelObserved.load()) markFailed();
						return false;
					}
					if (!readback.finish()) {
						if (!info.cancelObserved.load()) markFailed();
						return false;
					}
				} else {
					info.progress.store(100);
					info.completed.store(true);
				}
				return true;

			}

			// ---- progress monitor ------------------------------------------------

			/**
			 * @brief Waits one 500 ms monitor tick, interruptibly.
			 *
			 * Sleeps on a condition variable so shutdown wakes it immediately
			 * instead of waiting out a fixed sleep.
			 *
			 * @return false once shutdown was requested.
			 */
			bool waitForTick() {

				{
					std::unique_lock<std::mutex> lk(monMutex_);
					monCv_.wait_for(lk, std::chrono::milliseconds(500),
						[this] { return !monitoringActive_.load(); });
				}
				return monitoringActive_.load();

			}

			/**
			 * @brief Publishes logical bytes written and caps progress at 99% until the final
			 * flush succeeds.
			 */
			void publishProgress(std::uint64_t currentWritten) {

				auto& info = progressData_[progressIndex_];
				info.bytesWritten.store(currentWritten);
				info.progress.store(write_telemetry::transferPercent(currentWritten, fileSize_));

			}

			/**
			 * @brief Updates progress and smoothed speed independently of blocking device writes.
			 */
			void monitorLoop() {

				write_telemetry::SpeedEstimator estimator(Clock::now(), write_telemetry::rawStallTimeoutSeconds);

				while (monitoringActive_.load()) {
					if (!waitForTick()) break;

					const auto now = Clock::now();
					const std::uint64_t currentWritten = directBytesWritten_.load();

					publishProgress(currentWritten);

					if (auto speed = estimator.sample(currentWritten, now))
						progressData_[progressIndex_].speed.store(*speed);
				}

			}

			// ---- reader thread ---------------------------------------------------

			/**
			 * @brief Wakes the writer with an end-of-stream marker.
			 * Record a read failure under the same queue lock so the writer sees it.
			 */
			void pushSentinel(bool failed) {

				{
					std::lock_guard<std::mutex> lk(qMutex_);
					if (failed) {
						readFailed_ = true;
						markFailed();
					}
					fullQ_.push_back({nullptr, 0});
				}
				qCv_.notify_all();

			}

			/**
			 * @brief Enqueues a filled buffer and wakes the writer.
			 */
			void pushFull(const Chunk& c) {

				{
					std::lock_guard<std::mutex> lk(qMutex_);
					fullQ_.push_back(c);
				}
				qCv_.notify_all();

			}

			/**
			 * @brief Waits for a free buffer, keeping the reader from outrunning the writer.
			 * @return False if the reader was stopped while waiting.
			 */
			bool acquireEmptyBuffer(Chunk& out) {

				std::unique_lock<std::mutex> lk(qMutex_);
				qCv_.wait(lk, [this] { return stopReader_ || !emptyQ_.empty(); });
				if (stopReader_) return false;
				out = emptyQ_.front();
				emptyQ_.pop_front();
				return true;

			}

			/**
			 * @brief Fills a buffer until the requested length, EOF or error.
			 * Retry EINTR (an interrupted system call) and accumulate partial reads.
			 * Only a zero-byte read means EOF.
			 * @param buf Transfer buffer used for the requested bytes.
			 * @param toRead Number of bytes requested from the input.
			 * @param[out] got Bytes actually read.
			 * @param[out] reachedEof True if read() returned zero.
			 * @return False on error or cancellation.
			 */
			bool readFully(char* buf, std::size_t toRead, std::size_t& got, bool& reachedEof) {

				got = 0;
				reachedEof = false;
				while (got < toRead) {
					if (isCancelled()) return false;
					posix::ssize_t r = posix::read(isoFd_, buf + got, toRead - got);
					if (r < 0) {
						if (posix::error() == posix::kEINTR) continue;
						return markFailed();
					}
					if (r == 0) {
						reachedEof = true;
						break;
					}
					got += static_cast<std::size_t>(r);
				}
				return true;

			}

			/**
			 * @brief Reader-thread body.
			 *
			 * Fills buffers until the padded size is read, zero-padding the tail.
			 * A source shorter than fstat reported is treated as a failure instead of
			 * being silently padded. Always ends by pushing the end-of-stream
			 * sentinel (unless told to stop).
			 *
			 * @par Utility
			 * Reading the ISO runs alongside writing to the USB drive, so neither has to
			 * wait for the other.
			 */
			void readerLoop() {

				std::uint64_t readTotal = 0;

				while (readTotal < paddedSize_ && !isCancelled()) {
					Chunk c;
					if (!acquireEmptyBuffer(c)) return;

					const std::size_t toRead = static_cast<std::size_t>(
						std::min<std::uint64_t>(bufferSize_, paddedSize_ - readTotal));

					std::size_t got = 0;
					bool reachedEof = false;

					if (!readFully(c.buf, toRead, got, reachedEof)) {
						pushSentinel(progressData_[progressIndex_].failed.load());
						return;
					}

					// A source shorter than fstat reported (truncated file) must
					// fail rather than be zero-padded silently.
					if (reachedEof && readTotal + got < fileSize_) {
						pushSentinel(true);
						return;
					}

					if (got < toRead)
						std::fill_n(c.buf + got, toRead - got, char{0});

					c.len = toRead;
					readTotal += toRead;
					pushFull(c);

					if (reachedEof) break;
				}

				pushSentinel(false);

			}

			// ---- writer (calling thread) -----------------------------------------

			/**
			 * @brief Blocks for the next filled buffer.
			 *
			 * @param[out] out The received chunk.
			 * @return false on the end-of-stream sentinel (reader finished, failed
			 *         or was cancelled).
			 */
			bool popFull(Chunk& out) {

				std::unique_lock<std::mutex> lk(qMutex_);
				qCv_.wait(lk, [this] { return !fullQ_.empty(); });
				out = fullQ_.front();
				fullQ_.pop_front();
				return out.len != 0;

			}

			/**
			 * @brief Returns a written buffer to the empty queue and wakes the reader.
			 */
			void recycle(char* buf) {

				{
					std::lock_guard<std::mutex> lk(qMutex_);
					emptyQ_.push_back({buf, 0});
				}
				qCv_.notify_all();

			}

			/**
			 * @brief Accounts for newly covered bytes, excluding replayed data.
			 *
			 * Updates the internal total (including padding) and the reported total,
			 * which is capped at the true file size so padding stays hidden.
			 *
			 * @par Utility
			 * Keeps the running total. The padding added to fill the last block is left
			 * out of the reported figure, so progress never goes beyond the real file size,
			 * but it is still counted internally to know when everything is done.
			 *
			 * @param written Newly covered bytes beyond the previous high-water mark.
			 */
			void recordWritten(std::size_t written) {

				// Cap reported progress at the true file size to hide padding.
				const std::uint64_t reportable = std::min<std::uint64_t>(
					static_cast<std::uint64_t>(written),
					fileSize_ - std::min(localBytesWritten_, fileSize_));

				localBytesWritten_ += static_cast<std::uint64_t>(written);
				directBytesWritten_.fetch_add(reportable);

			}

			/**
			 * @brief Checks cancellation and restores alignment after a partial write.
			 *
			 * Rewinds to the current chunk's starting offset when an unaligned
			 * short write occurs, subject to the per-chunk restart limit.
			 * Retries interrupted seeks and preserves the progress high-water mark.
			 *
			 * @param chunkStart Absolute starting offset of the current write chunk.
			 * @param done       Bytes written during the current attempt.
			 * @param restarts   Number of restarts for the current chunk.
			 * @return false on I/O failure or cancellation.
			 */
			bool recoverWriteAlignment(std::uint64_t chunkStart,
				std::size_t& done,
				unsigned& restarts) {

				if (isCancelled()) {
					cancelled_ = true;
					return false;
				}

				if (done % sectorSize_ == 0) return true;

				if (restarts == io::kMaxDirectWriteRestarts) {
					ioFailed_ = true;
					return markFailed();
				}

				++restarts;

				// Restore an absolute sector-aligned device offset.
				const auto start = static_cast<posix::off_t>(chunkStart);
				posix::off_t position;

				do {
					if (isCancelled()) {
						cancelled_ = true;
						return false;
					}

					position = posix::lseek(devFd_, start, posix::kSEEK_SET);
				} while (position == -1 && posix::error() == posix::kEINTR);

				if (position != start) {
					ioFailed_ = true;
					return markFailed();
				}

				done = 0;
				return true;

			}

			/**
			 * @brief Writes one buffer to the device.
			 *
			 * Handles partial writes, EINTR, cancellation and sector-aligned
			 * chunk replay. A high-water mark prevents replayed bytes from
			 * inflating progress.
			 *
			 * @param c Chunk to write.
			 * @return false on I/O failure or cancellation (ioFailed_ / cancelled_
			 *         say which).
			 */
			bool writeBuffer(const Chunk& c) {

				std::size_t offset = 0;

				while (offset < c.len) {
					const std::size_t len = std::min(c.len - offset, writeChunk_);
					const std::uint64_t chunkStart = localBytesWritten_;

					std::size_t done = 0;
					std::size_t highWater = 0;
					unsigned restarts = 0;

					while (done < len) {
						if (isCancelled()) {
							cancelled_ = true;
							return false;
						}

						const posix::ssize_t written =
							posix::write(devFd_, c.buf + offset + done, len - done);

						if (written < 0 && posix::error() == posix::kEINTR) continue;

						if (written <= 0 || static_cast<std::size_t>(written) > len - done) {
							ioFailed_ = true;
							return markFailed();
						}

						done += static_cast<std::size_t>(written);

						if (done > highWater) {
							recordWritten(done - highWater);
							highWater = done;
						}

						if (!recoverWriteAlignment(chunkStart, done, restarts)) return false;
					}

					offset += len;
				}

				return true;

			}

			/**
			 * @brief Writer loop (calling thread): pops full chunks, writes them, recycles buffers.
			 *
			 * @par Utility
			 * This is the main loop of the writing side: take a filled buffer, write it,
			 * hand it back. It is kept separate so errors can be handled in one place.
			 */
			void pumpToDevice() {

				Chunk c;
				while (popFull(c)) {
					if (isCancelled()) {
						cancelled_ = true;
						break;
					}
					if (!writeBuffer(c)) break;
					if (verify_) checksum_.update(c.buf, c.len);
					recycle(c.buf);
				}

			}

			// ---- state -----------------------------------------------------------

			const int      isoFd_;
			const int      devFd_;
			const std::uint64_t fileSize_;
			const std::uint64_t paddedSize_;
			const std::size_t   bufferSize_;
			const std::size_t   writeChunk_;
			const std::size_t   sectorSize_;

			std::vector<ProgressInfo>& progressData_;
			const std::size_t               progressIndex_;
			const bool verify_;
			char* const verifyBuffer_;
			usb_verify::Checksum64 checksum_;

			std::mutex              qMutex_;
			std::condition_variable qCv_;
			std::deque<Chunk>       emptyQ_;
			std::deque<Chunk>       fullQ_;
			bool                    stopReader_ = false;
			bool                    readFailed_ = false;

			std::atomic<std::uint64_t>   directBytesWritten_{0};
			std::atomic<bool>       monitoringActive_{true};
			std::mutex              monMutex_;
			std::condition_variable monCv_;

			std::thread       readerThread_;
			std::thread       monitorThread_;
			Clock::time_point startTime_;

			std::uint64_t localBytesWritten_ = 0;
			bool     cancelled_         = false;
			bool     ioFailed_          = false;
		};

	} // namespace stream

} // namespace

// ---------------------------------------------------------------------------
// Global scope: public entry point
// ---------------------------------------------------------------------------

/**
 * @brief Writes an ISO image to a raw block device, using a dedicated Windows
 *        writer or raw sector copy for other images (including hybrid ISOs).
 *
 * Opens the ISO once, validates it with iso_detect::hasIso9660OrUdfDescriptor, then checks
 * for Windows media with iso_detect::hasWindowsInstallSignatures. Windows images
 * are handed to writeWindowsIsoToDevice (multi-partition layout, FAT32+NTFS,
 * cluster tuning). Everything else is written as a raw image using O_DIRECT.
 *
 * @par Raw write path
 * Uses two 4 MiB sector-aligned buffers, rounded down to the device's
 * effective sector size (the larger of BLKSSZGET and BLKPBSZGET; the physical
 * size is best-effort) so O_DIRECT alignment holds on 512n, 512e and 4Kn
 * drives. A reader thread fills one buffer, including zero-padding of the
 * final partial sector, while the calling thread writes the other. Device
 * writes are sector-aligned and capped at 4 MiB to keep progress and
 * cancellation responsive on slow USB drives. Short reads mid-file are not
 * treated as EOF.
 *
 * @par Progress
 * A monitor thread samples the written-byte count every 500 ms and publishes
 * progress (capped at 99% until done) and a smoothed speed. Speed holds
 * through stalls and resets to 0 after 60 s without progress.
 *
 * @par Cancellation
 * Both reader and writer check the per-batch cancellation token and UI flag. On abort
 * they stop promptly and skip the final fsync.
 *
 * @param isoPath       Path to the source ISO.
 * @param device        Target block device (e.g. /dev/sdb).
 *                      WARNING: existing data is destroyed.
 * @param progressIndex Slot in the progress array for this operation.
 * @param progressData  Operation-local progress, speed and completion data.
 * @return true if the image was fully written and fsynced; false on I/O
 *         error, validation failure, cancellation or requested checksum failure.
 *         Optional direct readback includes the final sector padding.
 *
 * @see iso_detect::hasIso9660OrUdfDescriptor
 * @see iso_detect::hasWindowsInstallSignatures
 * @see writeWindowsIsoToDevice
 */
bool writeIsoToDevice(const std::string& isoPath, const std::string& device, std::size_t progressIndex, std::vector<ProgressInfo>& progressData) {

	const auto fail = [&] { return progress::markFailed(progressData, progressIndex); };
	auto& row = progressData[progressIndex];
	const auto& token = row.cancelToken;
	if (observeUsbWriteCancellation(token, &row.cancelObserved)) return false;

	io::FdGuard iso(posix::open(isoPath.c_str(), posix::kO_RDONLY));
	if (iso.fd == -1) return fail();

	posix::Stat sb;
	if (!io::prepareIso(iso.fd, sb)) return fail();

	if (iso_detect::hasWindowsInstallSignatures(iso.fd, sb.st_size))
		return writeWindowsIsoToDevice(isoPath, device, progressIndex, progressData);

	if (posix::lseek(iso.fd, 0, posix::kSEEK_SET) == -1) return fail();
	posix::posix_fadvise(iso.fd, 0, 0, posix::kPOSIX_FADV_SEQUENTIAL);

	if (observeUsbWriteCancellation(token, &row.cancelObserved)) return false;
	io::FdGuard dev(posix::open(device.c_str(),
		(progressData[progressIndex].verifyRequested ? posix::kO_RDWR : posix::kO_WRONLY) | posix::kO_DIRECT));
	if (dev.fd == -1) return fail();

	int sectorSize = 0;
	if (!io::queryEffectiveSectorSize(dev.fd, sectorSize)) return fail();

	const std::uint64_t fileSize = static_cast<std::uint64_t>(sb.st_size);
	if (fileSize == 0) return fail();

	const std::uint64_t paddedSize = ((fileSize + sectorSize - 1) / sectorSize) * sectorSize;

	std::size_t bufferSize = (io::kDesiredBuffer / sectorSize) * sectorSize;
	if (bufferSize == 0) bufferSize = sectorSize;

	// Device writes are capped at 4 MiB and kept sector-aligned so the
	// progress byte counter advances at fine granularity. With the current
	// 4 MiB buffers each buffer is one write(); the cap matters if
	// io::kDesiredBuffer is raised, because a single very large write() on a
	// slow USB drive (< 10 MB/s) blocks for many seconds and makes the
	// monitor's speed samples noisy. Must stay a multiple of sectorSize for
	// O_DIRECT.
	const std::size_t writeChunk = std::max<std::size_t>((io::kMaxWriteChunk / sectorSize) * sectorSize,
		static_cast<std::size_t>(sectorSize));

	io::IsoBufferPool buffers;
	if (!io::allocateAlignedBuffers(buffers, sectorSize, bufferSize)) return fail();

	stream::IsoStreamer streamer(iso.fd, dev.fd, stream::StreamGeometry{fileSize, paddedSize, bufferSize, writeChunk,
	                             static_cast<std::size_t>(sectorSize)}, buffers, progressData, progressIndex);
	return streamer.run();

}
