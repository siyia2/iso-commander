// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.ops.mount;

import std;
import isocmd.ops.mountRecords;

export {

void mountIsoFiles(const std::vector<std::string>& isoFiles, std::atomic<std::size_t>* completedTasks, std::atomic<std::size_t>* failedTasks, std::atomic<std::size_t>* skippedTasks, bool silentMode, std::atomic<std::size_t>* cancelledTasks = nullptr);

/// Number of stored mount records of the given kind.
std::size_t countMountRecords(MountRecKind kind);

/**
 * @brief Calls @p fn once per distinct mount result of @p kind, as a formatted line.
 *
 * Lines are produced in the same order verbosePrint() uses for string sets
 * (case-insensitive, by displayed path), duplicates are dropped, and only one
 * line exists in memory at a time. Defined in mount.cpp.
 */
void forEachMountLine(MountRecKind kind, const std::function<void(std::string_view)>& fn);

}
