// SPDX-License-Identifier: GPL-3.0-or-later

/** @file resort.cpp
 * @brief Refresh cached list ordering after display-mode changes.
 */
module isocmd.frontend.tui.list.resort;

import std;
import isocmd.backend.search.images.cache;
import isocmd.backend.database.isoList;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.threadpool.threadpool;
import isocmd.backend.threadpool.workerGroup;
import isocmd.backend.text.sort;

/**
 * @brief Submit every chunk directly to the shared pool during a filename-only toggle.
 *
 * The sorting setting still sizes the chunks. Only the pool limits concurrent execution.
 */
static void runToggleJobs(std::size_t count, const std::function<void(std::size_t)>& job) {
	WorkerGroup<void> group(getStaticThreadPool(), count);
	for (std::size_t i = 0; i < count; ++i) {
		group.submit([&job, i] { job(i); });
	}
	group.collect();
}

/**
 * @brief Re-sort cached lists after @c displayConfig::toggleNamesOnly changes.
 *
 * Each nonempty cache gets a coordinator that holds its mutex while the
 * shared pool runs sort and merge rounds. Join all coordinators before
 * returning to the UI.
 */
void sortAfterFilenamesOnlyFlag() {
	auto sortJob = [](std::vector<std::string>& list, std::mutex& mtx) {
		std::lock_guard<std::mutex> lock(mtx);
		sortFileList(list, runToggleJobs);
	};

	std::vector<std::jthread> workers;
	workers.reserve(9);

	// Inspect each cache under its own mutex before creating a worker.
	auto launchSort = [&](std::vector<std::string>& list, std::mutex& mtx) {
		std::lock_guard lock(mtx);
		if (!list.empty()) {
			workers.emplace_back(sortJob, std::ref(list), std::ref(mtx));
		}
	};

	// Launch only nonempty cache sorts
	{
		auto lock = isoListStore.lock();
		if (!isoListStore.view().empty()) {
			workers.emplace_back([] {
				auto lock = isoListStore.lock();
				sortFileList(isoListStore.mutableView(), runToggleJobs);
			});
		}
	}
	using Kind = ImageFormat;
	for (const auto kind : {Kind::Ccd, Kind::Mdf, Kind::Nrg, Kind::Daa,
	         Kind::Uif, Kind::B5i, Kind::Cdi, Kind::Pdi}) {
		auto& entry = imageCaches.entry(kind);
		launchSort(entry.files, entry.mutex);
	}

	// Block here until every single thread is finished to ensure sorting correctness for large lists
	for (auto& t : workers) {
		if (t.joinable()) {
			t.join();
		}
	}
}
