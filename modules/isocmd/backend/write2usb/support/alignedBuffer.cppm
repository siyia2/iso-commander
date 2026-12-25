// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file alignedBuffer.cppm
 * @brief Aligned USB storage and shared chunk transfer primitives.
 */

export module isocmd.backend.write2usb.support.alignedBuffer;

import std;
import isocmd.backend.platform.posix;

export {
	/**
	 * @brief Owns an aligned I/O buffer and releases it on scope exit.
	 *
	 * @struct AlignedBuffer
	 *
	 * Allocation size is rounded up to an alignment multiple, while @c size
	 * retains the requested capacity. Allocation failure is reported by ok().
	 * The buffer is neither copyable nor movable.
	 */
	struct AlignedBuffer {
		/**
		 * @brief Allocation owned by this object.
		 */
		char*       data = nullptr;

		/**
		 * @brief Requested capacity in bytes, before rounding.
		 */
		std::size_t size;

		/**
		 * @brief Allocates storage suitable for aligned I/O.
		 *
		 * @param size Requested capacity in bytes.
		 * @param alignment Nonzero alignment supported by std::aligned_alloc().
		 * @pre Rounding size up to alignment must not overflow std::size_t.
		 * @note Check ok() before using data; allocation failure leaves the pointer null.
		 */
		AlignedBuffer(std::size_t size, std::size_t alignment) : size(size) {
			std::size_t remainder    = size % alignment;
			std::size_t adjustedSize = (remainder == 0) ? size : (size + alignment - remainder);
			data = static_cast<char*>(std::aligned_alloc(alignment, adjustedSize));
		}

		/**
		 * @brief Disallow copy construction of this AlignedBuffer instance.
		 */
		AlignedBuffer(const AlignedBuffer&)            = delete;

		/**
		 * @brief Disallow copy assignment of this AlignedBuffer instance.
		 */
		AlignedBuffer& operator=(const AlignedBuffer&) = delete;

		/**
		 * @brief Disallow move construction of this AlignedBuffer instance.
		 */
		AlignedBuffer(AlignedBuffer&&)                 = delete;

		/**
		 * @brief Disallow move assignment of this AlignedBuffer instance.
		 */
		AlignedBuffer& operator=(AlignedBuffer&&)      = delete;

		/**
		 * @brief Frees the allocation, including a null pointer after allocation failure.
		 */
		~AlignedBuffer() {
			std::free(data);
		}

		/**
		 * @brief Reports whether allocation succeeded.
		 */
		bool ok() const { return data != nullptr; }

		/**
		 * @brief Allows contextual Boolean checks of allocation success.
		 */
		explicit operator bool() const { return ok(); }
	};

	namespace usb_io {
		inline constexpr posix::ssize_t cancelledRead = -2;

		/** @brief Fill a buffer, distinguishing EOF, errors and cancellation. */
		posix::ssize_t readChunk(int fd, char* data, std::size_t size, auto cancelled) {
			std::size_t total = 0;
			while (total < size) {
				if (cancelled()) {
					return cancelledRead;
				}
				const auto n = posix::read(fd, data + total, size - total);
				if (n < 0 && posix::error() == posix::kEINTR) {
					continue;
				}
				if (n < 0) {
					return -1;
				}
				if (!n) {
					break;
				}
				total += static_cast<std::size_t>(n);
			}
			return static_cast<posix::ssize_t>(total);
		}

		/**
		 * @brief Retry short writes without counting replayed bytes twice.
		 *
		 * The caller supplies sequential or positional I/O and controls how to
		 * rewind a misaligned partial write. A complete unaligned FAT tail is valid.
		 */
		bool writeChunk(std::size_t length, std::size_t alignment, auto writeAt,
			auto advance, auto rewind, auto cancelled) {
			std::size_t done = 0, highWater = 0;
			unsigned restarts = 0;
			while (done < length) {
				if (cancelled()) {
					return false;
				}
				const auto n = writeAt(done, length - done);
				if (n < 0 && posix::error() == posix::kEINTR) {
					continue;
				}
				if (n < 0) {
					return false;
				}
				if (!n || static_cast<std::size_t>(n) > length - done) {
					posix::error() = posix::kEIO;
					return false;
				}
				done += static_cast<std::size_t>(n);
				if (done > highWater) {
					advance(done, highWater);
					highWater = done;
				}
				if (done == length || done % alignment == 0) {
					continue;
				}
				if (++restarts > 8) {
					posix::error() = posix::kEIO;
					return false;
				}
				if (!rewind()) {
					return false;
				}
				done = 0;
			}
			return true;
		}
	} // namespace usb_io
}
