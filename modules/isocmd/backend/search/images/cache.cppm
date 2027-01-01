// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cache.cppm
 * @brief Per-format image caches and read-only search snapshots.
 */

export module isocmd.backend.search.images.cache;

import std;
import isocmd.backend.converters.shared.imageFormat;

export {
	/** @brief Cached image paths and their associated synchronization mutex. */
	struct ImageCacheEntry {
		std::vector<std::string> files;
		std::mutex mutex;
	};

	/**
	 * @brief Own an immutable set of path copies for one discovery pass.
	 *
	 * Lookup views point into the snapshot arena, independent of the live
	 * cache. Keep the snapshot alive until every reader has finished.
	 */
	class ImageCacheSnapshot {
	public:
		/** @brief Start with no cached paths. */
		ImageCacheSnapshot() = default;
		/** @brief Copy path bytes while the caller keeps the source list stable. */
		explicit ImageCacheSnapshot(const std::vector<std::string>& files);

		/** @brief Test the exact path spelling without consulting the live cache. */
		bool contains(std::string_view path) const { return paths_.contains(path); }
		/** @brief Count distinct paths in the snapshot. */
		std::size_t size() const { return paths_.size(); }

	private:
		std::pmr::monotonic_buffer_resource storage_;
		std::pmr::unordered_set<std::string_view> paths_{&storage_};
	};

	/** @brief Owns and manages independent caches for supported image formats. */
	class ImageCacheStore {
	public:

		/**
		 * @brief Returns direct access to the specified cache entry.
		 * @note Callers must hold the entry mutex or access the cache
		 * from the UI thread after workers have joined.
		 */
		ImageCacheEntry& entry(ImageFormat kind) { return entries_[static_cast<std::size_t>(kind)]; }

		/** @brief Returns a snapshot of cached paths under the entry mutex. */
		ImageCacheSnapshot lookupSnapshot(ImageFormat kind);

		/** @brief Removes all occurrences of a path under the entry mutex. */
		void erasePath(ImageFormat kind, const std::string& path);

	private:
		std::array<ImageCacheEntry, std::size(imageFormats)> entries_;
	};

	/** @brief Shared image cache store. */
	inline ImageCacheStore imageCaches;
}
