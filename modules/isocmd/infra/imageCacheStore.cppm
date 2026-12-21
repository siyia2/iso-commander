// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file imageCacheStore.cppm
 * @brief Per-format image caches and read-only search snapshots.
 */

export module isocmd.infra.imageCacheStore;

import std;

export {

	/// Cached image paths and their associated synchronization mutex.
	struct ImageCacheEntry {
		std::vector<std::string> files;
		std::mutex mutex;
	};

	/// Owns and manages independent caches for supported image formats.
	class ImageCacheStore {
	public:
		/// Supported image cache categories.
		enum class Kind { binImg, mdfMds, nrg, daaGbi, uif, b5i, cdi, pdi };

		/**
		 * @brief Returns direct access to the specified cache entry.
		 * @note Callers must hold the entry mutex or access the cache
		 * from the UI thread after workers have joined.
		 */
		ImageCacheEntry& entry(Kind kind) { return entries_[static_cast<std::size_t>(kind)]; }

		/// Returns a snapshot of cached paths under the entry mutex.
		std::unordered_set<std::string> lookupSnapshot(Kind kind);

		/// Removes all occurrences of a path under the entry mutex.
		void erasePath(Kind kind, const std::string& path);

		/**
		 * @brief Resolves an image format key to its cache category.
		 * @return The matching category, or std::nullopt for an unknown key.
		 */
		static std::optional<Kind> kindFor(std::string_view mode) {
			if (mode == "bin") return Kind::binImg;
			if (mode == "mdf") return Kind::mdfMds;
			if (mode == "nrg") return Kind::nrg;
			if (mode == "daa") return Kind::daaGbi;
			if (mode == "uif") return Kind::uif;
			if (mode == "b5i") return Kind::b5i;
			if (mode == "cdi") return Kind::cdi;
			if (mode == "pdi") return Kind::pdi;
			return std::nullopt;
		}

	private:
		std::array<ImageCacheEntry, 8> entries_;
	};

	/// Shared image cache store.
	inline ImageCacheStore imageCaches;

}
