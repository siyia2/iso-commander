// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file sort.cppm
 * @brief Natural ordering and sorting of paths and list entries.
 */

export module isocmd.backend.text.sort;

import std;

export {
	/**
	 * @brief Compares two strings using case-insensitive natural ordering.
	 */
	int naturalCompare(std::string_view a, std::string_view b);

	/**
	 * @brief Sort strings in ordinary case-sensitive lexicographical order.
	 */
	void sortStringsLexically(std::vector<std::string>& files);

	/**
	 * @brief Run independent sort or merge jobs under the shared list sorting limit.
	 */
	void runSortJobs(std::size_t count, const std::function<void(std::size_t)>& job);

	/**
	 * @brief Performs an in-place, case-insensitive lexicographical sort on a vector of strings.
	 * Useful for ensuring file lists appear in alphabetical order regardless of casing.
	 */
	void sortFilesCaseInsensitive(std::vector<std::string>& files);

	/** @brief Scheduler for independent jobs in a sorting round. */
	using SortRound = void (*)(std::size_t, const std::function<void(std::size_t)>&);

	/** @brief Sort a file list using the supplied round scheduler. */
	void sortFileList(std::vector<std::string>& files, SortRound runRound);
}
