// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.search.backend.searchObservers;

import std;

export extern "C++" {

/**
 * @brief Optional, presentation-independent notifications from search workers.
 *
 * Callbacks run synchronously on the notifying thread and may run concurrently.
 * Callers must serialize shared output and keep captures alive until all tasks
 * finish. Error arguments are borrowed for the duration of the callback only.
 * Cancellation notifications are emitted once per scan task that observes it.
 * Progress counts represent shared 100-file milestones, not a notification for
 * each file; workers publish any remaining count before returning.
 */
struct SearchObservers {
	std::function<void(std::size_t)> progress{};
	std::function<void(std::string_view, std::string_view)> error{};
	std::function<void()> cancelled{};
};

/** @brief Worker-local file count, published in batches to the shared total. */
class SearchFileCounter {
public:
	SearchFileCounter(std::atomic<std::size_t>& total, const SearchObservers& observers)
	    : total_(total), observers_(observers) {}
	SearchFileCounter(const SearchFileCounter&) = delete;
	SearchFileCounter& operator=(const SearchFileCounter&) = delete;

	// Preserve counts even if traversal or an observer throws; never call an
	// observer from the destructor.
	~SearchFileCounter() {
		if (pending_) total_.fetch_add(pending_, std::memory_order_relaxed);
	}

	void recordFile() {
		if (++pending_ == interval) flush();
	}

	void flush() {
		if (!pending_) return;
		const auto count = std::exchange(pending_, 0);
		const auto previous = total_.fetch_add(count, std::memory_order_relaxed);
		const auto current = previous + count;
		if (current / interval != previous / interval && observers_.progress)
			observers_.progress(current / interval * interval);
	}

private:
	static constexpr std::size_t interval = 100;
	std::atomic<std::size_t>& total_;
	const SearchObservers& observers_;
	std::size_t pending_ = 0;
};

} // extern "C++"
