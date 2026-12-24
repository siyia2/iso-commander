// SPDX-License-Identifier: GPL-3.0-or-later

/** @file records.cpp
 * @brief Cached mount-point component parsing.
 */
module isocmd.ops.mounts.records;

import std;
import isocmd.infra.stringCaches;

/**
 * @brief Parses a complex mount point name into structural components.
 * @details Expected format: "directoryISOs/filename~hash".
 * Used primarily for unmount displays to style different parts of the path.
 *
 * @param dir The directory string view to parse.
 * @return A tuple of {DirectoryISOs/Part, FilenamePart, ~HashPart}.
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

