// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file alignedBuffer.cppm
 * @brief Scope-bound aligned storage for USB I/O.
 */

export module isocmd.write2usb.util.alignedBuffer;

import std;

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
		void*       ptr  = nullptr;

		/**
		 * @brief Byte-access alias of ptr.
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
		 * @note Check ok() before using data; allocation failure leaves both pointers null.
		 */
		AlignedBuffer(std::size_t size, std::size_t alignment) : size(size) {

			std::size_t remainder    = size % alignment;
			std::size_t adjustedSize = (remainder == 0) ? size : (size + alignment - remainder);
			ptr = std::aligned_alloc(alignment, adjustedSize);
			if (ptr) {
				data = static_cast<char*>(ptr);
			}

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

			std::free(ptr);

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

}
