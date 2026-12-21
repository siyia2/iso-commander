// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file threadCaps.cppm
 * @brief Concurrency limits for file operations and image processing.
 */

export module isocmd.infra.threadCaps;

import std;

export {

	/// Global concurrency limits for worker threads.
	namespace GlobalThreadCaps {

		/// Global upper limit on worker thread usage.
		inline std::size_t MAX_USEFUL_THREADS = 16;

		// High I/O

		/// Thread cap for copy and move operations.
		inline std::size_t CPMV_THREAD_CAP = 4;

		/// Thread cap for image conversion operations.
		inline std::size_t CONV_THREAD_CAP = 4;

		// Moderate I/O

		/// Thread cap for mount operations.
		inline std::size_t MOUNT_THREAD_CAP = 8;

		/// Thread cap for ISO DB cleanup operations.
		inline std::size_t CLEAN_THREAD_CAP = 4;

		// Low I/O

		/// Thread cap for unmount operations.
		inline std::size_t UMOUNT_THREAD_CAP = 8;

		/// Thread cap for file removal operations.
		inline std::size_t RM_THREAD_CAP = 8;

		// Lightweight operations

		/// Thread cap for sorting operations.
		inline std::size_t SORT_THREAD_CAP = 2;

		/// Thread cap for filtering operations.
		inline std::size_t FILTER_THREAD_CAP = 2;

	}

}
