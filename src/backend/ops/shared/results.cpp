// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file results.cpp
 * @brief Publication and cleanup of batch diagnostics and monotonic timing.
 */

module isocmd.backend.ops.shared.results;

import std;
import isocmd.backend.ops.mounts.records;
import isocmd.backend.ops.shared.diagnostics;

VerboseResultStore verboseResults;

/** @brief Flush all worker messages when one category reaches its threshold. */
void BatchReporter::addSuccess(std::string message) {
	completed.push_back(std::move(message));
	if (completed.size() >= limit) {
		flush();
	}
}

/** @brief Buffer a failed transfer for batched publication. */
void BatchReporter::addError(std::string message) {
	failed.push_back(std::move(message));
	if (failed.size() >= limit) {
		flush();
	}
}

/** @brief Move the worker's strings into their deduplicated output sets. */
void BatchReporter::flush() {
	if (completed.empty() && failed.empty() && skipped.empty()) {
		return;
	}
	std::lock_guard lock(mutex);
	auto publish = [](auto& local, auto& shared) {
		shared.insert(std::make_move_iterator(local.begin()), std::make_move_iterator(local.end()));
		local.clear();
	};
	publish(completed, successes);
	publish(failed, errors);
	if (!skipped.empty()) {
		publish(skipped, skips);
	}
}

/**
 * @brief Clear operation messages and release stored mount, unmount and transfer records.
 */
void VerboseResultStore::clear() {
	sets_.operationCompleted.clear();
	sets_.operationFailed.clear();
	sets_.operationSkipped.clear();
	sets_.uniqueErrorTokenMessages.clear();
	std::vector<MountRecord>().swap(sets_.mountRecords); // also release capacity
	std::vector<UmountRecord>().swap(sets_.umountRecords);
	std::vector<diagnostics::TransferRecord>().swap(sets_.transferRecords);
	std::vector<diagnostics::ConversionRecord>().swap(sets_.conversionRecords);
}

/** @brief Reset the shared result store between batches. */
void clearGlobalVerboseSets() { verboseResults.clear(); }

/**
 * @brief Return the steady-clock timestamp in nanoseconds for measuring durations.
 */
std::int64_t monotonicNowNs() {
	return std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

