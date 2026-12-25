// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file reporting.cppm
 * @brief Progress, error and cancellation callbacks for directory searches.
 */

export module isocmd.common.search.backend.reporting;

import std;

export {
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
	struct SearchCallbacks {
		std::function<void(std::size_t)> progress{};
		std::function<void(std::string_view, std::string_view)> error{};
		std::function<void()> cancelled{};
	};

	/**
	 * @brief Worker-local file count, published in batches to the shared total.
	 */
	class SearchFileCounter {
	public:
		/**
		 * @brief Bind a worker's buffered file count to the shared scan total and callbacks.
		 */
		SearchFileCounter(std::atomic<std::size_t>& total, const SearchCallbacks& callbacks)
			: total_(total), callbacks_(callbacks) {}

		/**
		 * @brief Disallow copy construction of this SearchFileCounter instance.
		 */
		SearchFileCounter(const SearchFileCounter&) = delete;

		/**
		 * @brief Disallow copy assignment of this SearchFileCounter instance.
		 */
		SearchFileCounter& operator=(const SearchFileCounter&) = delete;

		/**
		 * Preserve counts even if traversal or a callback throws; never call an
		 * callback from the destructor.
		 */
		/**
		 * @brief Publish remaining file counts without invoking callbacks during destruction.
		 */
		~SearchFileCounter() {
			if (pending_) {
				total_.fetch_add(pending_, std::memory_order_relaxed);
			}
		}

		/**
		 * @brief Count one visited file and publish the next complete reporting interval.
		 */
		void recordFile() {
			if (++pending_ == interval) {
				flush();
			}
		}

		/**
		 * @brief Add buffered file visits to the total and notify the progress callback at interval
		 * boundaries.
		 */
		void flush() {
			if (!pending_) {
				return;
			}
			const auto count = std::exchange(pending_, 0);
			const auto previous = total_.fetch_add(count, std::memory_order_relaxed);
			const auto current = previous + count;
			if (current / interval != previous / interval && callbacks_.progress) {
				callbacks_.progress(current / interval * interval);
			}
		}

	private:
		static constexpr std::size_t interval = 100;
		std::atomic<std::size_t>& total_;
		const SearchCallbacks& callbacks_;
		std::size_t pending_ = 0;
	};
}
