// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mount.cppm
 * @brief ISO mounting and mount operation results.
 */

export module isocmd.backend.ops.mounts.mount;

import std;

export {
	/**
	 * @brief Mount a worker's image batch and record completed, skipped, failed and cancelled outcomes.
	 */
	void mountIsoFiles(const std::vector<std::string>& isoFiles, std::atomic<std::size_t>* completedTasks, std::atomic<std::size_t>* failedTasks, std::atomic<std::size_t>* skippedTasks, bool silentMode, std::atomic<std::size_t>* cancelledTasks = nullptr);

}
