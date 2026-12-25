// SPDX-License-Identifier: GPL-3.0-or-later

/** @file records.cpp
 * @brief Cached mount-point component parsing.
 */
module isocmd.common.ops.mounts.records;

import std;
import isocmd.common.infra.stringCaches;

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

