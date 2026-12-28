// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file writer.cpp
 * @brief Raw ISO streaming to USB devices and optional checksum verification.
 *
 * The reader and writer exchange aligned buffers. Progress and verification
 * track the logical image bytes separately from direct I/O padding.
 */

/**
 * Writes raw ISO images to USB devices and dispatches Windows media to the filesystem-based writer.
 */

module isocmd.backend.write2usb.iso.writer;

import std;
import isocmd.backend.platform.posix;
import isocmd.backend.write2usb.support.alignedBuffer;
import isocmd.backend.write2usb.state.telemetry;
import isocmd.backend.write2usb.support.checksum;
import isocmd.backend.write2usb.state.task;
import isocmd.backend.write2usb.iso.detection;
import isocmd.backend.write2usb.windows.writer;

namespace {
	/**
	 * Write pipeline
	 */

	/**
	 * io: descriptors, sector size, buffers, ISO preparation
	 */
	namespace io {
		/**
		 * @brief Target size of each I/O buffer (rounded down to a sector multiple at use).
		 */
		constexpr std::size_t kDesiredBuffer  = 4 * 1024 * 1024;

		using IsoBufferPool = std::array<AlignedBuffer, 2>;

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
				if (fd != -1) {
					posix::close(fd);
				}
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

		/** @brief Request read access only when the raw writer can perform verification. */
		int openRawTarget(const std::string& device, bool verifyRequested) {
			const int access = verifyRequested && usb_verify::checksumSupported() ? posix::kO_RDWR : posix::kO_WRONLY;
			return posix::open(device.c_str(), access | posix::kO_DIRECT | posix::kO_EXCL | posix::kO_CLOEXEC);
		}

		/** @brief Serialize cooperating writers across all stages, including external formatters. */
		bool lockWriter(int fd) {
			posix::FileLock lock{};
			lock.l_type = posix::kF_WRLCK;
			lock.l_whence = posix::kSEEK_SET;
			return fd >= 0 && posix::fcntl(fd, posix::kF_OFD_SETLK, &lock) == 0;
		}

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

			if (posix::ioctl(devFd, posix::kBLKSSZGET, &logical) < 0 || logical <= 0) {
				return false;
			}
			if (posix::ioctl(devFd, posix::kBLKPBSZGET, &physical) < 0 || physical <= 0) {
				physical = logical;
			}

			sectorSize = std::max(logical, physical);
			return true;
		}

		/**
		 * @brief Validates the ISO, rewinds it, and fetches its stat information.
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

	/**
	 * stream: the threaded ISO -> device transfer
	 */
	namespace stream {
		using write_telemetry::Clock;
		using io::IsoBufferPool;

		/**
		 * @brief Logical sizes and direct-I/O geometry for a raw ISO transfer.
		 */
		struct StreamGeometry {
			std::uint64_t fileSize, paddedSize;
			std::size_t bufferSize, sectorSize;
		};

		/**
		 * @brief Streams an ISO to a block device using double buffering.
		 *
		 * A reader thread fills aligned buffers from the ISO (zero-padding the tail);
		 * the calling thread writes them to the device with O_DIRECT; a monitor
		 * thread publishes progress and speed. Two fixed slots alternate in FIFO order.
		 * Single use: construct, call run() once.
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
			 * @param row           Stable progress slot for this writer.
			 */
			IsoStreamer(int isoFd, int devFd, const StreamGeometry& geometry,
				IsoBufferPool& buffers, ProgressInfo& row)
				: isoFd_(isoFd), devFd_(devFd), geometry_(geometry), row_(row),
				  verify_(row.verifyRequested && usb_verify::checksumSupported()), buffers_(buffers) {}

			/**
			 * @brief Runs the transfer to completion, failure or cancellation.
			 *
			 * Starts the helper threads, writes on the calling thread, joins the
			 * helpers, advises the kernel that source pages can be dropped,
			 * flushes the device and performs any requested verification.
			 *
			 * @return true if every byte was written and flushed; false on read
			 *         failure, write or flush failure, cancellation or failed verification.
			 */
			bool run() {
				startTime_ = Clock::now();

				try {
					monitorThread_ = std::thread([this] { monitorLoop(); });
					readerThread_  = std::thread([this] { readerLoop(); });
					pumpToDevice();
				} catch (...) {
					shutdownThreads();
					return row_.fail();
				}

				shutdownThreads();

				if (row_.failed.load()) {
					return false;
				}

				posix::posix_fadvise(isoFd_, 0, 0, posix::kPOSIX_FADV_DONTNEED);

				while (!aborted()) {
					if (posix::fsync(devFd_) == 0) {
						return finishIfComplete();
					}
					if (posix::error() == posix::kEINTR) {
						continue;
					}
					return row_.fail();
				}

				return false;
			}

		private:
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
				return observeUsbWriteCancellation(row_.cancelToken, &row_.cancelObserved);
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
			bool aborted() {
				writerCancelled_ = writerCancelled_ || isCancelled();
				return writerCancelled_;
			}

			/**
			 * lifecycle
			 */

			/**
			 * @brief Stops and joins the reader and monitor threads.
			 *
			 * Wake a reader waiting for space even on write failure. Repeated calls
			 * from the owning thread are harmless.
			 */
			void shutdownThreads() {
				if (std::exchange(threadsStopped_, true)) {
					return;
				}
				stopReader_.store(true);
				freeSlots_.release();
				if (readerThread_.joinable()) {
					readerThread_.join();
				}
				stopMonitor_.set_value();
				if (monitorThread_.joinable()) {
					monitorThread_.join();
				}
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
				if (localBytesWritten_ < geometry_.paddedSize) {
					return false;
				}

				// The complete image was written and fsynced independently of readback.
				row_.writeCompleted.store(true);
				if (row_.verifyRequested && aborted()) {
					return false;
				}

				row_.speed.store(write_telemetry::averageSpeed(geometry_.fileSize, startTime_));
				row_.bytesWritten.store(directBytesWritten_.load());
				if (!usb_verify::checkVerificationSupport(row_)) {
					return true;
				}
				if (verify_) {
					usb_verify::ReadbackProgress readback(row_, geometry_.paddedSize);
					std::uint64_t actual = 0;
					if (posix::lseek(devFd_, 0, posix::kSEEK_SET) != 0 ||
						!usb_verify::readChecksum(devFd_, geometry_.paddedSize, buffers_.front().data, geometry_.bufferSize,
							geometry_.sectorSize, readback, actual) || actual != checksum_.value ||
						!readback.finish()) {
						return row_.failUnlessCancelled();
					}
				} else {
					row_.complete();
				}
				return true;
			}

			/**
			 * progress monitor
			 */

			/**
			 * @brief Updates progress and smoothed speed independently of blocking device writes.
			 */
			void monitorLoop() {
				write_telemetry::SpeedEstimator estimator(Clock::now(), write_telemetry::rawStallTimeoutSeconds);

				auto stop = stopMonitor_.get_future();
				while (stop.wait_for(std::chrono::milliseconds(500)) == std::future_status::timeout) {
					write_telemetry::update(row_, estimator, directBytesWritten_, geometry_.fileSize);
				}
			}

			/**
			 * reader thread
			 */

			/**
			 * @brief Fill the next slot, padding only at the declared end of the image.
			 * A zero length tells the consumer to stop on cancellation or failure.
			 */
			std::size_t fillSlot(char* data, std::uint64_t offset) {
				const auto size = std::min<std::uint64_t>(geometry_.bufferSize, geometry_.paddedSize - offset);
				const auto logicalSize = std::min<std::uint64_t>(size, geometry_.fileSize - offset);
				const auto n = usb_io::readChunk(isoFd_, data, logicalSize, [this] { return isCancelled(); });
				if (n == usb_io::cancelledRead) {
					return 0;
				}
				if (n < 0 || static_cast<std::uint64_t>(n) != logicalSize) {
					row_.fail();
					return 0;
				}
				std::fill(data + n, data + size, char{0});
				return size;
			}

			/** @brief Publish slots in order. Never reuse one until the writer releases it. */
			void readerLoop() {
				std::uint64_t offset = 0;
				for (std::size_t i = 0; offset < geometry_.paddedSize; i ^= 1) {
					freeSlots_.acquire();
					if (stopReader_.load()) {
						return;
					}
					const auto length = fillSlot(buffers_[i].data, offset);
					lengths_[i] = length;
					ready_.release();
					if (!length) {
						return;
					}
					offset += length;
				}
			}

			/** @brief Restore direct-write alignment after a misaligned short write. */
			bool rewindChunk() {
				const auto start = static_cast<posix::off_t>(localBytesWritten_);
				while (!aborted()) {
					const auto position = posix::lseek(devFd_, start, posix::kSEEK_SET);
					if (position == start) {
						return true;
					}
					if (position != -1 || posix::error() != posix::kEINTR) {
						return false;
					}
				}
				return false;
			}

			/** @brief Publish the logical high-water mark, excluding sector padding. */
			bool writeBuffer(char* data, std::size_t length) {
				auto writeAt = [&](std::size_t done, std::size_t count) {
					return posix::write(devFd_, data + done, count);
				};
				auto advance = [&](std::size_t done, std::size_t) {
					directBytesWritten_.store(std::min(localBytesWritten_ + done, geometry_.fileSize));
				};
				if (!usb_io::writeChunk(length, geometry_.sectorSize, writeAt, advance,
						[this] { return rewindChunk(); }, [this] { return aborted(); })) {
					return writerCancelled_ ? false : row_.fail();
				}

				localBytesWritten_ += length;
				if (aborted()) {
					return false;
				}
				if (verify_) {
					checksum_.update(data, length);
				}
				return true;
			}

			/** @brief Consume each slot once, hashing the exact padded bytes written. */
			void pumpToDevice() {
				for (std::size_t i = 0; localBytesWritten_ < geometry_.paddedSize; i ^= 1) {
					ready_.acquire();
					const auto length = lengths_[i];
					if (!length || !writeBuffer(buffers_[i].data, length)) {
						return;
					}
					freeSlots_.release();
				}
			}

			/**
			 * state
			 */

			const int      isoFd_;
			const int      devFd_;
			const StreamGeometry geometry_;
			ProgressInfo& row_;
			const bool verify_;
			IsoBufferPool& buffers_;
			usb_verify::Checksum64 checksum_;

			std::array<std::size_t, 2> lengths_{};
			/**
			 * Two reusable slots plus one shutdown wake-up for a blocked producer.
			 */
			std::counting_semaphore<3> freeSlots_{2};
			std::counting_semaphore<2> ready_{0};
			std::atomic<bool> stopReader_{false};
			std::atomic<std::uint64_t> directBytesWritten_{0};
			std::promise<void> stopMonitor_;
			std::thread       readerThread_;
			std::thread       monitorThread_;
			Clock::time_point startTime_;

			std::uint64_t localBytesWritten_ = 0;
			bool writerCancelled_ = false;
			bool threadsStopped_ = false;
		};
	} // namespace stream
} // namespace

/**
 * Global scope: public entry point
 */

/**
 * @brief Writes an ISO image to a raw block device, using a dedicated Windows
 *        writer or raw sector copy for other images (including hybrid ISOs).
 *
 * Opens the ISO once, validates it with iso_detect::hasIso9660OrUdfDescriptor, then checks
 * for Windows media with iso_detect::hasWindowsInstallSignatures. Windows images
 * are handed to writeWindowsIsoToDevice for a FAT32-only or FAT32 plus
 * NTFS layout. Everything else is written as a raw image using O_DIRECT and O_EXCL.
 * The raw destination is exclusively claimed for writing and optional verification;
 * conflicting claims cause open to fail. The descriptor guard releases the claim on exit.
 * Both paths check any captured disk generation on the opened device.
 *
 * @par Security: 10 — Capacity at write time
 * Recheck the captured capacity on the opened device. Raw writes must fit
 * the image rounded up to the effective sector size, including zero padding.
 * The Windows path checks the source size before handoff and the planned
 * file payload before wiping.
 *
 * @par Device claims
 * An advisory open-file-description lock serializes cooperating writers on the same node.
 * Both the source ISO and raw destination descriptors use O_CLOEXEC.
 * The Windows writer does not use this raw destination open; it claims the
 * target separately during signature wiping.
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
 * Reader and writer observe the batch token and UI flag between operations.
 * Cancellation observed before the flush skips fsync. In-flight I/O may
 * finish later, and cancellation can also occur during verification.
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
	auto& row = progressData[progressIndex];
	const auto& token = row.cancelToken;
	if (observeUsbWriteCancellation(token, &row.cancelObserved)) {
		return false;
	}

	io::FdGuard iso(posix::open(isoPath.c_str(), posix::kO_RDONLY | posix::kO_CLOEXEC | posix::kO_NOFOLLOW));
	if (iso.fd == -1) {
		return row.fail();
	}

	posix::Stat sb;
	if (!io::prepareIso(iso.fd, sb)) {
		return row.fail();
	}

	if (iso_detect::hasWindowsInstallSignatures(iso.fd, sb.st_size)) {
		io::FdGuard claim(posix::open(device.c_str(), posix::kO_RDWR | posix::kO_CLOEXEC));
		if (!io::lockWriter(claim.fd) || !row.target.matches(claim.fd, sb.st_size)) {
			return row.fail();
		}
		return writeWindowsIsoToDevice(isoPath, device, progressIndex, progressData);
	}

	if (posix::lseek(iso.fd, 0, posix::kSEEK_SET) == -1) {
		return row.fail();
	}
	posix::posix_fadvise(iso.fd, 0, 0, posix::kPOSIX_FADV_SEQUENTIAL);

	if (observeUsbWriteCancellation(token, &row.cancelObserved)) {
		return false;
	}
	io::FdGuard dev(io::openRawTarget(device, row.verifyRequested));
	if (!io::lockWriter(dev.fd)) {
		return row.fail();
	}

	int sectorSize = 0;
	if (!io::queryEffectiveSectorSize(dev.fd, sectorSize)) {
		return row.fail();
	}

	const std::uint64_t fileSize = static_cast<std::uint64_t>(sb.st_size);
	if (fileSize == 0) {
		return row.fail();
	}

	const std::uint64_t paddedSize = ((fileSize + sectorSize - 1) / sectorSize) * sectorSize;
	if (!row.target.matches(dev.fd, paddedSize)) {
		return row.fail();
	}

	const auto alignment = static_cast<std::size_t>(sectorSize);
	const auto bufferSize = std::max(alignment, io::kDesiredBuffer / alignment * alignment);
	io::IsoBufferPool buffers{AlignedBuffer(bufferSize, alignment), AlignedBuffer(bufferSize, alignment)};
	if (!std::ranges::all_of(buffers, &AlignedBuffer::ok)) {
		return row.fail();
	}

	const stream::StreamGeometry geometry{fileSize, paddedSize, bufferSize, alignment};
	stream::IsoStreamer streamer(iso.fd, dev.fd, geometry, buffers, row);
	return streamer.run();
}
