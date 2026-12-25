// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file umount.cppm
 * @brief Unmount requests and cleanup of mount directories.
 */

export module isocmd.backend.ops.mounts.umount;

import std;

export {
	/**
	 * @brief Performs unmount operations on a list of ISO mount points.
	 */
	void unmountISO(const std::vector<std::string>& isoDirs, std::atomic<std::size_t>* completedTasks, std::atomic<std::size_t>* failedTasks, bool silentMode, std::atomic<std::size_t>* cancelledTasks = nullptr);

	/**
	 * @brief Like forEachMountLine(), for unmount results. Defined in umount.cpp.
	 */
	void forEachUmountLine(bool completed, const std::function<void(std::string_view)>& fn);
}
