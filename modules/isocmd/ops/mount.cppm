// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mount.cppm
 * @brief ISO mounting and mount operation results.
 */

export module isocmd.ops.mount;

import std;
import isocmd.ops.mountRecords;

export {

	/**
	 * @brief Mount a worker's image batch and record completed, skipped, failed and cancelled outcomes.
	 */
	void mountIsoFiles(const std::vector<std::string>& isoFiles, std::atomic<std::size_t>* completedTasks, std::atomic<std::size_t>* failedTasks, std::atomic<std::size_t>* skippedTasks, bool silentMode, std::atomic<std::size_t>* cancelledTasks = nullptr);

	/**
	 * @brief Calls @p fn once per distinct mount result of @p kind, as a formatted line.
	 *
	 * Lines are produced in the same order verbosePrint() uses for string sets
	 * (case-insensitive, by displayed path), duplicates are dropped, and only one
	 * line exists in memory at a time. Defined in mount.cpp.
	 */
	void forEachMountLine(MountRecKind kind, const std::function<void(std::string_view)>& fn);

}
