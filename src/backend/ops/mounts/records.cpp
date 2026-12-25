// SPDX-License-Identifier: GPL-3.0-or-later

/** @file records.cpp
 * @brief Mount-point naming and cached component parsing.
 */
module isocmd.backend.ops.mounts.records;

import std;
import isocmd.backend.text.caches;

/**
 * @brief Split a mount path for styled unmount listings.
 * @details For `/mnt/ISOs/<stem>~<suffix>`, split after `ISOs/` and before
 * the last tilde. Without the directory marker the entire input is the
 * prefix. Without a tilde after the marker the suffix is empty.
 *
 * @param dir The directory string view to parse.
 * @return Views of the directory prefix, stem and suffix including its tilde.
 */
std::tuple<std::string_view, std::string_view, std::string_view> parseMountPointComponents(std::string_view dir) {
	static constexpr std::string_view kDelim = "ISOs/";

	auto& cache = GlobalCaches::cachedParsesForUmount;
	if (auto it = cache.find(dir); it != cache.end()) {
		return it->second;
	}

	const auto delimiter = dir.find(kDelim);
	const auto start = delimiter == dir.npos ? dir.size() : delimiter + kDelim.size();
	const auto tilde = dir.find_last_of('~');
	const auto split = tilde == dir.npos || tilde < start ? dir.size() : tilde;
	auto [it, inserted] = cache.try_emplace(std::string(dir), dir.substr(0, start),
	                                      dir.substr(start, split - start), dir.substr(split));
	return it->second;
}

/**
 * Mount point naming
 */

namespace {
	/**
	 * @brief Computes a deterministic 5-character base-36 mount point suffix from a path.
	 *
	 * Uses FNV-1a for a stable, platform-independent hash (unlike std::hash).
	 */
	std::string mountPointSuffix(const std::string& isoPath) {
		std::uint64_t h = 14695981039346656037ULL;
		for (unsigned char c : isoPath) {
			h ^= c;
			h *= 1099511628211ULL;
		}

		static constexpr std::string_view kBase36 =
			"0123456789abcdefghijklmnopqrstuvwxyz";

		char out[6] = {};
		for (int i = 0; i < 5; ++i) {
			out[i] = kBase36[h % 36];
			h /= 36;
		}
		return out;
	}
} // namespace

/**
 * @brief "/mnt/ISOs/<stem>~<suffix>"
 */
std::string buildMountPoint(const std::string& isoFile) {
	std::string mountPoint;
	mountPoint.reserve(256); // Typical path length
	mountPoint = "/mnt/ISOs/";
	mountPoint += std::filesystem::path(isoFile).stem().string();
	mountPoint += "~";
	mountPoint += mountPointSuffix(isoFile);
	return mountPoint;
}
