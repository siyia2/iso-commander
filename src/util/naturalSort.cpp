// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file naturalSort.cpp
 * @brief Case-insensitive natural sorting of paths and list entries.
 */

module isocmd.util.sort;

import std;
import isocmd.infra.imageCacheStore;
import isocmd.infra.isoList;
import isocmd.infra.threadCaps;
import isocmd.threadpool.threadpool;
import isocmd.threadpool.workerGroup;
import isocmd.ui.display.listDisplayState;

/**
 * @brief Share the ordinary string sort across discovery and CLI callers.
 */
void sortStringsLexically(std::vector<std::string>& files) {

	std::sort(files.begin(), files.end());

}

namespace {

	/**
	 * @brief Tests whether a byte is an ASCII decimal digit.
	 */
	constexpr bool isDecimalDigit(char c) noexcept {

		return static_cast<unsigned int>(static_cast<unsigned char>(c)) - '0' < 10;

	}

	/**
	 * @brief Compares significant decimal digits, advancing both positions.
	 * Run length takes precedence over the first differing digit.
	 */
	int compareSignificantDigits(std::string_view a, std::string_view b,
		std::size_t& i, std::size_t& j) {

		const std::size_t size_a = a.size(), size_b = b.size();
		int digit_cmp = 0;
		while (i < size_a && j < size_b &&
			isDecimalDigit(a[i]) && isDecimalDigit(b[j])) {
			if (digit_cmp == 0 && a[i] != b[j])
				digit_cmp = a[i] < b[j] ? -1 : 1;
			++i;
			++j;
		}
		if (i < size_a && isDecimalDigit(a[i])) return 1;
		if (j < size_b && isDecimalDigit(b[j])) return -1;
		return digit_cmp;

	}

	/**
	 * @brief Compares paired decimal runs, using leading zeros as a tie-break.
	 * On equality, both positions advance past their complete decimal runs.
	 */
	int compareDecimalRuns(std::string_view a, std::string_view b,
		std::size_t& i, std::size_t& j) {

		const std::size_t size_a = a.size(), size_b = b.size();
		const std::size_t begin_a = i, begin_b = j;
		while (i < size_a && a[i] == '0') ++i;
		while (j < size_b && b[j] == '0') ++j;
		const std::size_t zeros_a = i - begin_a, zeros_b = j - begin_b;

		const int digit_cmp = compareSignificantDigits(a, b, i, j);
		if (digit_cmp != 0) return digit_cmp;
		if (zeros_a != zeros_b) return zeros_a < zeros_b ? -1 : 1;
		return 0;

	}

} // namespace

/**
 * @brief Compares strings in natural order without allocating temporary storage.
 *
 * Equal non-digit bytes bypass case folding. Decimal runs are compared by
 * significant length, digit contents and finally leading-zero count. For
 * unequal bytes outside paired decimal runs, case folding and the original-case
 * tie-break retain the existing ordering at the first differing character.
 */
int naturalCompare(std::string_view a, std::string_view b) {

	std::size_t i = 0, j = 0;
	const std::size_t size_a = a.size(), size_b = b.size();

	while (i < size_a && j < size_b) {
		const char ca = a[i], cb = b[j];
		if (isDecimalDigit(ca) && isDecimalDigit(cb)) {
			const int cmp = compareDecimalRuns(a, b, i, j);
			if (cmp != 0) return cmp;
		} else {
			if (ca != cb) {
				const char folded_a = static_cast<char>(std::tolower(static_cast<unsigned char>(ca)));
				const char folded_b = static_cast<char>(std::tolower(static_cast<unsigned char>(cb)));
				if (folded_a != folded_b) return folded_a < folded_b ? -1 : 1;
				return ca < cb ? -1 : 1;
			}
			++i;
			++j;
		}
	}

	return i < size_a ? 1 : j < size_b ? -1 : 0;

}

/**
 * @brief Reserve workers across concurrent lists and distribute one round of independent jobs.
 *
 * Only callers wait for capacity. Pool workers claim further chunks until the round ends.
 * The reservation outlives the worker group even when submission or a comparison throws.
 */
void runSortJobs(std::size_t count, const std::function<void(std::size_t)>& job) {

	if (!count) return;
	auto& pool = getStaticThreadPool();
	const auto limit = std::min(pool.threadCount(), GlobalThreadCaps::SORT_THREAD_CAP);
	static std::atomic<std::size_t> reserved{0};

	auto used = reserved.load();
	std::size_t workers;
	for (;;) {
		if (used >= limit) {
			reserved.wait(used);
			used = reserved.load();
			continue;
		}
		workers = std::min(count, limit - used);
		if (reserved.compare_exchange_weak(used, used + workers)) break;
	}

	/** @brief Release the worker slots reserved for a sort or merge round on scope exit. */
	struct Reservation {
		std::size_t slots;

		/**
		 * @brief Return the round's slots and wake other list coordinators.
		 */
		~Reservation() {
			reserved.fetch_sub(slots);
			reserved.notify_all();
		}
	} reservation{workers};

	std::atomic<std::size_t> next{0};
	WorkerGroup<void> group(pool, workers);
	for (std::size_t i = 0; i < workers; ++i) {
		group.submit([&] {
			for (;;) {
				const auto index = next.fetch_add(1, std::memory_order_relaxed);
				if (index >= count) break;
				job(index);
			}
		});
	}
	group.collect();

}

using SortRound = void (*)(std::size_t, const std::function<void(std::size_t)>&);

/**
 * @brief Skip shared directories once per list, without splitting a numeric run.
 * Keep only a length because sorting can move any of the original strings.
 */
static std::size_t commonDirectoryLength(const std::vector<std::string>& files) {
	std::string_view prefix = files.front();
	prefix = prefix.substr(0, prefix.rfind('/') + 1);
	for (const auto& file : files) {
		if (prefix.empty()) break;
		if (file.starts_with(prefix)) continue;
		const auto end = std::mismatch(prefix.begin(), prefix.end(), file.begin(), file.end()).first;
		prefix = prefix.substr(0, end - prefix.begin());
		prefix = prefix.substr(0, prefix.rfind('/') + 1);
	}
	return prefix.size();
}

/**
 * @brief Sorts file paths using case-insensitive natural ordering.
 *
 * Sorts the supplied file paths using a parallel divide-and-conquer merge-sort
 * strategy. Natural ordering is used so that embedded numeric portions are
 * compared by numeric value rather than lexicographically.
 *
 * When @c displayConfig::toggleNamesOnly is enabled, only the filename component
 * after the final '/' is used for comparison. The original path strings are not
 * modified.
 *
 * The sorting operation:
 * - Divides the input into multiple independently sortable chunks.
 * - Sorts the chunks concurrently using the application's static ThreadPool.
 * - Merges adjacent sorted chunks in parallel over multiple passes.
 * - Uses the supplied scheduler for both sorting and merging.
 *
 * The comparator uses std::string_view when extracting filename components,
 * avoiding allocations and copies when @p namesOnly is enabled. Path
 * manipulation is therefore performed without constructing temporary strings.
 *
 * @param runRound Scheduler for independent jobs in a single round.
 * @param files Vector of file paths to sort. The vector is reordered in place.
 *
 * @note The function returns immediately when @p files is empty.
 *
 * @note The sorting algorithm uses the application's shared static ThreadPool
 *       rather than creating dedicated worker threads.
 *
 * @note Parallel sorting is particularly beneficial for larger collections.
 *       The number of chunks is scaled according to the input size and available
 *       sorting threads.
 *
 * @note The function does not allocate memory for filename substrings. The
 *       std::string_view objects refer directly to the existing strings in
 *       @p files.
 *
 * @warning The strings referenced by any temporary std::string_view must not be
 *          modified or destroyed while the corresponding comparison is active.
 *          This requirement is satisfied internally because the views are used
 *          only during individual comparator invocations.
 */
static void sortFileList(std::vector<std::string>& files, SortRound runRound) {

	if (files.empty()) return;

	const bool namesOnly = displayConfig::toggleNamesOnly;
	ThreadPool& pool = getStaticThreadPool();

	const std::size_t numThreads =
		std::min(pool.threadCount(),
			GlobalThreadCaps::SORT_THREAD_CAP);

	const std::size_t n = files.size();

	const std::size_t numChunks =
		std::min<std::size_t>(numThreads * 2, n / 1000 + 1);

	const std::size_t chunkSize =
		(n + numChunks - 1) / numChunks;

	const auto shared = namesOnly ? 0 : commonDirectoryLength(files);
	auto comparator = [namesOnly, shared](std::string_view a, std::string_view b) {
		if (namesOnly) {
			a.remove_prefix(a.rfind('/') + 1);
			b.remove_prefix(b.rfind('/') + 1);
		} else {
			a.remove_prefix(shared);
			b.remove_prefix(shared);
		}

		return naturalCompare(a, b) < 0;

	};

	const auto first = files.begin();
	runRound(1 + (n - 1) / chunkSize, [&](std::size_t index) {
		const auto start = index * chunkSize;
		const auto end = std::min(n, start + chunkSize);
		std::sort(first + start, first + end, comparator);
	});

	// Merge complete pairs of runs, leaving any unpaired tail for the next round.
	for (auto width = chunkSize; width < n; width *= 2) {
		const auto pairs = ((n - 1) / width + 1) / 2;
		runRound(pairs, [&](std::size_t index) {
			const auto start = index * 2 * width;
			const auto end = std::min(n, start + 2 * width);
			std::inplace_merge(first + start, first + start + width, first + end, comparator);
		});
	}

}

/**
 * @brief Apply the shared sorting limit to ordinary lists in either display mode.
 */
void sortFilesCaseInsensitive(std::vector<std::string>& files) {

	sortFileList(files, runSortJobs);

}

/**
 * @brief Submit every chunk directly to the shared pool during a filename-only toggle.
 *
 * The sorting setting still sizes the chunks. Only the pool limits concurrent execution.
 */
static void runToggleJobs(std::size_t count, const std::function<void(std::size_t)>& job) {

	WorkerGroup<void> group(getStaticThreadPool(), count);
	for (std::size_t i = 0; i < count; ++i)
		group.submit([&job, i] { job(i); });
	group.collect();

}

/**
 * @brief Triggered when the 'filenamesOnly' flag is toggled.
 *
 * Re-sorts nonempty global file caches in parallel. This function
 * blocks the calling thread until all caches are fully sorted, ensuring
 * data consistency before the UI refreshes.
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
		if (!list.empty()) workers.emplace_back(sortJob, std::ref(list), std::ref(mtx));
	};

	// Launch only nonempty cache sorts
	{
		auto lock = isoListStore.lock();
		if (!isoListStore.view().empty()) workers.emplace_back([] {
			auto lock = isoListStore.lock();
			sortFileList(isoListStore.mutableView(), runToggleJobs);
		});
	}
	using Kind = ImageFormat;
	for (const auto kind : {Kind::Ccd, Kind::Mdf, Kind::Nrg, Kind::Daa,
	         Kind::Uif, Kind::B5i, Kind::Cdi, Kind::Pdi}) {
		auto& entry = imageCaches.entry(kind);
		launchSort(entry.files, entry.mutex);
	}

	// Block here until every single thread is finished to ensure sorting correctness for large lists
	for (auto& t : workers) {
		if (t.joinable()) t.join();
	}

}
