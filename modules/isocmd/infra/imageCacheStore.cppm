// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file imageCacheStore.cppm
 * @brief Per-format image caches and read-only search snapshots.
 */

export module isocmd.infra.imageCacheStore;

import std;
export import isocmd.converters.shared.imageFormat;

export {

	/// Cached image paths and their associated synchronization mutex.
	struct ImageCacheEntry {
		std::vector<std::string> files;
		std::mutex mutex;
	};

	/// Owns and manages independent caches for supported image formats.
	class ImageCacheStore {
	public:
		/**
		 * @brief Returns direct access to the specified cache entry.
		 * @note Callers must hold the entry mutex or access the cache
		 * from the UI thread after workers have joined.
		 */
		ImageCacheEntry& entry(ImageFormat kind) { return entries_[static_cast<std::size_t>(kind)]; }

		/// Returns a snapshot of cached paths under the entry mutex.
		std::unordered_set<std::string> lookupSnapshot(ImageFormat kind);

		/// Removes all occurrences of a path under the entry mutex.
		void erasePath(ImageFormat kind, const std::string& path);

		/// Look up a primary menu key, excluding extension aliases.
		ImageCacheEntry* find(std::string_view key) {
			const auto* info = imageInfoForKey(key);
			return info ? &entry(info->format) : nullptr;
		}

		/// Iterate in format order for startup reservation and coordinated sorting.
		std::span<ImageCacheEntry> entries() { return entries_; }

	private:
		std::array<ImageCacheEntry, std::size(imageFormats)> entries_;
	};

	/// Shared image cache store.
	inline ImageCacheStore imageCaches;

}
