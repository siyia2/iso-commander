// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.ops.umount;

import std;

export {

void unmountISO(const std::vector<std::string>& isoDirs, std::atomic<std::size_t>* completedTasks, std::atomic<std::size_t>* failedTasks, bool silentMode, std::atomic<std::size_t>* cancelledTasks = nullptr);

/// Number of stored unmount records (completed or failed).
std::size_t countUmountRecords(bool completed);

/// Like forEachMountLine(), for unmount results. Defined in umount.cpp.
void forEachUmountLine(bool completed, const std::function<void(std::string_view)>& fn);

}
