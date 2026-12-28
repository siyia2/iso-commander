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
		// Empty means ordering has not been established for the current contents.
		std::optional<bool> sortedNamesOnly;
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
		std::unordered_set<std::string> lookupSnapshot(ImageFormat kind);

		/** @brief Removes all occurrences of a path under the entry mutex. */
		void erasePath(ImageFormat kind, const std::string& path);

		/**
		 * @brief Resolves an image format key to its cache category.
		 * @return The matching category, or std::nullopt for an unknown key.
		 */
		static std::optional<ImageFormat> kindFor(std::string_view mode) {
			if (const auto* info = imageInfoForKey(mode)) {
				return info->format;
			}
			return std::nullopt;
		}

	private:
		std::array<ImageCacheEntry, 8> entries_;
	};

	/** @brief Shared image cache store. */
	inline ImageCacheStore imageCaches;
}
