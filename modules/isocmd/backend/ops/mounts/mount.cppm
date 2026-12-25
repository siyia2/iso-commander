// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mount.cppm
 * @brief ISO mounting and mount operation results.
 */

export module isocmd.backend.ops.mounts.mount;

import std;
import isocmd.backend.ops.mounts.records;

export {
	/**
	 * @brief Mount a worker's image batch and record completed, skipped, failed and cancelled outcomes.
	 */
	void mountIsoFiles(const std::vector<std::string>& isoFiles, std::atomic<std::size_t>* completedTasks, std::atomic<std::size_t>* failedTasks, std::atomic<std::size_t>* skippedTasks, bool silentMode, std::atomic<std::size_t>* cancelledTasks = nullptr);

	/**
	 * @brief Calls @p fn once per distinct mount result of @p kind, as a formatted line.
	 *
	 * Results are sorted by displayed path, ignoring case. When paths compare
	 * equal, the sorter formats both records to break the tie. During output,
	 * the previous line is retained to suppress exact duplicates.
	 */
	void forEachMountLine(MountRecKind kind, const std::function<void(std::string_view)>& fn);
}
