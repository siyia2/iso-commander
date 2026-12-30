// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file workerGroup.cppm
 * @brief Worker lifetime management and ordered collection of parallel results.
 *
 * Submitted jobs can borrow caller-owned data. The group waits for unfinished
 * jobs before leaving scope, including during exception unwinding.
 */

export module isocmd.backend.threadpool.workerGroup;

import std;
import isocmd.backend.threadpool.threadpool;

/**
 * @brief Own all futures before borrowing any inputs. During exception unwinding,
 * unfinished jobs must stop using their captures before the caller resumes.
 * The group is confined to its submitting thread; declare it after borrowed
 * state and keep the pool alive until the group is destroyed. Do not block a
 * pool worker on a group that needs the same pool to make progress.
 */
export template <class Result> class WorkerGroup {
	ThreadPool& pool;
	std::vector<std::future<Result>> jobs;

public:
	/**
	 * @brief Borrow the pool and reserve future storage for the expected submissions.
	 */
	WorkerGroup(ThreadPool& pool, std::size_t count) : pool(pool) {
		jobs.reserve(count);
	}

	/**
	 * @brief Disallow copy construction of this WorkerGroup instance.
	 */
	WorkerGroup(const WorkerGroup&) = delete;

	/**
	 * @brief Disallow copy assignment of this WorkerGroup instance.
	 */
	WorkerGroup& operator=(const WorkerGroup&) = delete;

	/**
	 * @brief Wait for every outstanding job before borrowed state can leave scope.
	 */
	~WorkerGroup() {
		wait();
	}

	/**
	 * @brief Store a future for the submitted job, reserving storage before starting the worker.
	 */
	template <class F> void submit(F&& fn) {
		// If capacity was underestimated, allocate before starting another job.
		if (jobs.size() == jobs.capacity()) {
			jobs.reserve(jobs.size() * 2 + 1);
		}
		jobs.push_back(pool.enqueue(std::forward<F>(fn)));
	}

	/**
	 * @brief Wait for all remaining jobs without retrieving results or propagating worker exceptions.
	 */
	void wait() noexcept {
		for (auto& job : jobs) {
			if (job.valid()) {
				job.wait();
			}
		}
	}

	/**
	 * @brief Explicit retrieval propagates the first exception in submission order.
	 */
	void collect()
		requires std::is_void_v<Result> {
		for (auto& job : jobs) {
			job.get();
		}
	}

	/**
	 * @brief Retrieve results in submission order and propagate the first worker exception.
	 */
	template <class Sink> void collect(Sink consume) {
		for (auto& job : jobs) {
			if constexpr (std::is_void_v<Result>) {
				job.get();
				consume();
			} else {
				consume(job.get());
			}
		}
	}
};

/**
 * @brief Partition a range into contiguous jobs and deliver their results in order.
 */
export template <class Work, class Sink>
void processChunks(std::size_t count, std::size_t cap, Work work, Sink consume) {
	if (!count || !cap) {
		return;
	}
	auto& pool = getStaticThreadPool();
	const auto workers = std::min({pool.threadCount(), cap, count});
	const auto step = 1 + (count - 1) / workers;
	WorkerGroup<std::invoke_result_t<Work&, std::size_t, std::size_t>> group(pool, workers);
	for (std::size_t begin = 0; begin < count; begin += step) {
		const auto end = std::min(count, begin + step);
		group.submit([&work, begin, end] { return work(begin, end); });
	}
	group.collect(consume);
}
