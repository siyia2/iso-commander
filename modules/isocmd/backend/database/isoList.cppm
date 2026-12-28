// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file isoList.cppm
 * @brief In-memory ISO paths shared by list operations.
 */

export module isocmd.backend.database.isoList;

import std;

export {
	/** @brief Owns the shared ISO file list and its synchronization mutex. */
	class IsoListStore {
		std::mutex mutex_;
		std::atomic<bool> dirty_{true};
		std::atomic<std::uint64_t> revision_{0};
		std::vector<std::string> files_;

	public:
		/** @brief Requests a reload of the in-memory ISO list. */
		void markDirty() { dirty_.store(true); }

		/** @brief Consumes the pending reload request. */
		bool consumeDirty() { return dirty_.exchange(false); }

		/** @brief Container type for ISO file paths. */
		using Paths = std::vector<std::string>;

		/**
		 * @brief Returns a read-only view of the ISO file list.
		 * @note Borrowed views retain their identity across reloads.
		 * Callers must hold the lock or be in a quiescent session phase.
		 */
		const Paths& view() const { return files_; }

		/**
		 * @brief Returns a mutable view of the ISO file list.
		 * @note The same synchronization requirements as view() apply.
		 */
		Paths& mutableView() { ++revision_; return files_; }

		/** @brief Revision of mutable access; callers retain the existing lock contract. */
		std::uint64_t revision() const { return revision_.load(); }

		/** @brief Acquires and returns an exclusive lock on the ISO file list. */
		std::unique_lock<std::mutex> lock() { return std::unique_lock(mutex_); }

		/** @brief Returns a deferred lock without acquiring the mutex. */
		std::unique_lock<std::mutex> deferredLock() { return std::unique_lock(mutex_, std::defer_lock); }

		/**
		 * @brief Reserves list capacity without changing its size.
		 * @note Requires external synchronization.
		 */
		void reserve(std::size_t count) { files_.reserve(count); }

		/**
		 * @brief Clears the list and releases its allocated storage.
		 * @note Requires external synchronization.
		 */
		void release() { ++revision_; Paths().swap(files_); }
	};

	/** @brief Shared ISO file list store. */
	inline IsoListStore isoListStore;
}
