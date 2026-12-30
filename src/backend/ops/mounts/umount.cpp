// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file umount.cpp
 * @brief Filesystem unmounting and mount directory cleanup.
 */

module;

#include <libmount/libmount.h>

module isocmd.backend.ops.mounts.umount;

import std;
import isocmd.backend.ops.mounts.paths;
import isocmd.backend.platform.posix;
import isocmd.backend.infra.cancellation;
import isocmd.backend.ops.shared.results;

/**
 * @brief Attempts to unmount one ISO and remove its mount point directory.
 * @return True on successful unmount or removal of a stale empty directory.
 */
static bool tryUnmountISO(const std::string& isoDir) {
	// Allocate an isolated libmount context for this mount point.
	libmnt_context* ctx = mnt_new_context();
	if (!ctx) {
		return false;
	}

	mnt_context_set_target(ctx, isoDir.c_str());
	mnt_context_enable_lazy(ctx, 1);    // Matches MNT_DETACH
	mnt_context_enable_loopdel(ctx, 1); // Cleans up /dev/loopX

	const int result = mnt_context_umount(ctx);
	mnt_free_context(ctx);

	// An empty filesystem can still be mounted. Only count stale-directory
	// cleanup when the kernel actually removes the directory.
	const bool removed = posix::rmdir(isoDir.c_str()) == 0;
	return result == 0 || removed;
}

/**
 * @brief Performs unmount operations on a list of ISO mount points.
 *
 * Each mount point uses an isolated libmount context, lazy detach and
 * automatic loop device cleanup. Verbose records are published in batches.
 *
 * @param isoDirs        Vector of mount point directories to unmount.
 * @param completedTasks Atomic counter incremented for each successful unmount.
 * @param failedTasks    Atomic counter incremented for each failure
 *                       (including cancellation and context allocation failure).
 * @param silentMode     Suppresses all message generation; only counters are updated.
 * @param cancelledTasks Optional counter incremented for each cancelled unmount.
 *
 * @warning Requires root (geteuid() == 0). Without it every entry gets "root_error".
 */
void unmountISO(
	const std::vector<std::string>& isoDirs,
	std::atomic<std::size_t>* completedTasks,
	std::atomic<std::size_t>* failedTasks,
	bool silentMode,
	std::atomic<std::size_t>* cancelledTasks) {
	const bool hasRoot = (posix::geteuid() == 0);
	// Results are kept as compact records (directory + message key) and turned into
	// lines only when they are printed; see forEachUmountLine().
	std::vector<UmountRecord> tempRecords;
	constexpr std::size_t kBatchSize = 50;
	if (!silentMode) {
		tempRecords.reserve(kBatchSize);
	}
	auto flushTemporaryBuffers = [&]() {
		if (silentMode || tempRecords.empty()) {
			return;
		}
		verboseResults.publish(tempRecords);
		tempRecords.clear();
	};
	auto record = [&](const std::string& isoDir, const char* messageKey, bool completed) {
		if (!silentMode) {
			tempRecords.push_back({isoDir, messageKey, completed});
		}
	};
	auto maybeFlush = [&]() {
		if (!silentMode && tempRecords.size() >= kBatchSize) {
			flushTemporaryBuffers();
		}
	};

	if (!hasRoot) {
		if (!silentMode) {
			for (const auto& isoDir : isoDirs) {
				record(isoDir, "root_error", false);
			}
			flushTemporaryBuffers();
		}
		failedTasks->fetch_add(isoDirs.size(), std::memory_order_relaxed);
		return;
	}
	for (const auto& isoDir : isoDirs) {
		if (GlobalState::g_operationCancelled.load(std::memory_order_relaxed)) {
			record(isoDir, "cancel", false);
			if (cancelledTasks) {
				cancelledTasks->fetch_add(1, std::memory_order_relaxed);
			}
			failedTasks->fetch_add(1, std::memory_order_relaxed);
			maybeFlush();
			continue;
		}

		if (tryUnmountISO(isoDir)) {
			completedTasks->fetch_add(1, std::memory_order_relaxed);
			record(isoDir, "success", true);
		} else {
			failedTasks->fetch_add(1, std::memory_order_relaxed);
			record(isoDir, "error", false);
		}
		maybeFlush();
	}
	flushTemporaryBuffers();
}
