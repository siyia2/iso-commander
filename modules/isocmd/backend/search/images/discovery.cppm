// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file discovery.cppm
 * @brief Legacy image discovery and cache synchronization.
 */

export module isocmd.backend.search.images.discovery;

import std;
import isocmd.backend.search.images.cache;
import isocmd.backend.search.reporting;
import isocmd.backend.converters.shared.imageFormat;

export {
	/** @brief Classify a native path with optional exact suffix and backend restrictions. */
	std::optional<ImageFormat> classifyImagePath(std::string_view path,
		const std::unordered_set<std::string>* extensions = nullptr,
		std::optional<ImageFormat> kind = std::nullopt, bool descriptors = false);

	/** @brief Logical descriptors paired with their explicitly selected physical members. */
	using ImageMemberGroups = std::unordered_map<std::string, std::vector<std::string>>;

	/** @brief Group selected members into logical jobs and optionally retain their reporting paths. */
	void groupImageOperands(std::unordered_set<std::string>& files, std::optional<ImageFormat> kind = std::nullopt,
		ImageMemberGroups* selectedMembers = nullptr);

	/** @brief Consume a discovery result, preserving any paths already collected. */
	void mergeImagePaths(std::unordered_set<std::string>& destination, std::unordered_set<std::string>&& found);

	/** @brief Search all supported formats in one pass without reading or updating image caches.
	 * Explicit roots are scanned separately at the requested depth. Nested symlinks are skipped.
	 * Optional lowercase extension keys select exact suffixes, not entire backends.
	 */
	std::unordered_set<std::string> discoverImageFiles(const std::vector<std::string>& inputPaths,
		int maxDepth, const SearchCallbacks& callbacks,
		const std::unordered_set<std::string>& extensions = {});

	/**
	 * @brief Scans paths in parallel and returns the selected cache after merging.
	 *
	 * The caller owns cancellation setup/reset and terminal state. All workers
	 * share one immutable cache snapshot taken before task submission and finish
	 * before return. discoveredImagePaths receives newly discovered paths;
	 * if cancellation is requested before the cache merge, these paths are discarded
	 * and the existing cache is returned unchanged. previousCacheSize records the
	 * previous cache size. Progress is reported every
	 * 100 regular files and once at the end of a nonempty scan.
	 */
	std::vector<std::string> discoverAndCacheImageFiles(const std::vector<std::string>& inputPaths,
		std::unordered_set<std::string>& discoveredImagePaths,
		int& previousCacheSize, ImageFormat kind,
		const SearchCallbacks& callbacks,
		std::atomic<std::size_t>& totalFiles);
}
