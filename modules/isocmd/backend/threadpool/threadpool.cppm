// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file threadpool.cppm
 * @brief Worker threads, task submission and the shared task queue.
 *
 * MoveOnlyTask stores jobs that cannot be copied. TaskQueue is a Michael–Scott
 * first-in, first-out queue that uses atomic pointers instead of a queue mutex.
 * Hazard pointers (see threadpool.cpp) prevent a removed node from being freed
 * while another thread may still use it. Workers sleep with atomic wait/notify
 * when there is no work.
 */

export module isocmd.backend.threadpool.threadpool;

import std;
import isocmd.backend.threadpool.moveOnlyTask;

export {
	/**
	 * @brief Runs submitted jobs on a fixed number of worker threads.
	 *
	 * enqueue() returns a future: the caller can wait for the result or receive
	 * an exception thrown by the job. The destructor shuts down the pool.
	 *
	 * A single atomic 64-bit state tracks pending jobs (bits 63–32), the shutdown
	 * flag (bit 31) and running jobs (bits 30–0). Updating the shutdown flag in
	 * this same value wakes waiting workers without losing either count.
	 * Workers wait when no work is pending and are notified on submission or shutdown.
	 * Concurrent producers are supported while the pool is running. The owner
	 * must stop and join producers before shutdown; shutdown calls must be
	 * serialized and must not originate from a pool worker. No submission is
	 * permitted after shutdown. Workers must not wait for the pool to become idle.
	 * Queue publication precedes the pending credit; claiming transfers one
	 * pending credit to active atomically. Completion releases one active credit.
	 *
	 * @code
	 * ThreadPool pool(4);
	 * auto result = pool.enqueue([x = 7] { return x * x; });
	 * // result.get() returns 49.
	 * pool.waitAllTasksCompleted();
	 * @endcode
	 */
	class ThreadPool {
	private:
		const std::size_t num_threads;

		alignas(64) std::atomic<std::uint64_t> task_state{0};

		static constexpr std::uint64_t PENDING_ONE = std::uint64_t(1) << 32;
		static constexpr std::uint64_t ACTIVE_ONE  = std::uint64_t(1);
		static constexpr std::uint64_t STOP_BIT    = std::uint64_t(1) << 31;
		static constexpr std::uint64_t ACTIVE_MASK = STOP_BIT - 1;

		std::vector<std::thread> workers;

		/**
		 * @brief Embedded Michael–Scott FIFO for MoveOnlyTask, reclaimed via hazard pointers.
		 *
		 * Only the layout and declarations are needed by pool importers. Node
		 * construction, CAS loops and reclamation live in threadpool.cpp.
		 */
		class TaskQueue {
			struct Node;
			alignas(64) std::atomic<Node*> head;
			alignas(64) std::atomic<Node*> tail;
			struct Slot;
			struct Guard;
			std::atomic<Slot*> slots{nullptr};

		public:
			/**
			 * @brief Initialize the FIFO with a shared dummy head and tail node.
			 */
			TaskQueue();

			/**
			 * @brief Reclaim live and retired nodes after all queue users have stopped.
			 */
			~TaskQueue();

			/**
			 * @brief Disallow copy construction of this TaskQueue instance.
			 */
			TaskQueue(const TaskQueue&) = delete;

			/**
			 * @brief Disallow copy assignment of this TaskQueue instance.
			 */
			TaskQueue& operator=(const TaskQueue&) = delete;

			/**
			 * @brief Link a prepared job at the tail, helping advance a lagging tail pointer.
			 */
			void enqueuePrepared(MoveOnlyTask&& value);

			/**
			 * @brief Claim the next job while protecting both queue nodes and return false for an
			 * empty queue.
			 */
			bool dequeue(MoveOnlyTask& result);
		};

		TaskQueue task_queue;

		/**
		 * @brief Extract the number of queued tasks from the packed worker state.
		 */
		static std::uint32_t pendingFromState(std::uint64_t s) noexcept {
			return static_cast<std::uint32_t>(s >> 32);
		}

		/**
		 * @brief Extract the number of running tasks from the packed worker state.
		 */
		static std::uint32_t activeFromState(std::uint64_t s) noexcept {
			return static_cast<std::uint32_t>(s & ACTIVE_MASK);
		}

		/**
		 * @brief Test the shutdown bit in the packed worker state.
		 */
		static bool stopFromState(std::uint64_t s) noexcept { return (s & STOP_BIT) != 0; }

		/**
		 * @brief Publishes an already type-erased task and wakes a worker.
		 */
		void submitTask(MoveOnlyTask task);

		/**
		 * @brief Execute the claimed task and notify idle waiters after the last completion.
		 */
		void runTask(MoveOnlyTask& task);

		/**
		 * @brief Claim queued tasks until shutdown, waiting on the packed task state when idle.
		 */
		void workerThread();

	public:
		/**
		 * @brief Start the specified number of worker threads for this pool.
		 */
		explicit ThreadPool(std::size_t n);

		/**
		 * @brief Shut down the pool and join all workers.
		 */
		~ThreadPool();

		/**
		 * Submit a bound, zero-argument callable; capture any required arguments.
		 */
		/**
		 * @brief Submit a callable and return a future for its result or exception.
		 */
		template <class F>
		auto enqueue(F&& f) -> std::future<std::invoke_result_t<F>> {
			// The packaged task owns the result and propagates exceptions through the future.
			std::packaged_task<std::invoke_result_t<F>()> job(
				[func = std::forward<F>(f)]() mutable -> decltype(auto) { return std::move(func)(); });
			auto result = job.get_future();
			submitTask(std::move(job));
			return result;
		}

		/**
		 * @brief Blocks until no task is pending or running.
		 */
		void waitAllTasksCompleted();

		/**
		 * @brief Stops all workers and discards tasks that never started.
		 * @pre No concurrent producers or shutdown calls; caller is not a pool worker.
		 */
		void shutdown();

		/**
		 * @brief Report whether both the queued and running task counts are zero.
		 */
		bool isIdle() const {
			std::uint64_t s = task_state.load(std::memory_order_acquire);
			return pendingFromState(s) == 0 && activeFromState(s) == 0;
		}

		/**
		 * @brief Return the configured number of worker threads.
		 */
		std::size_t threadCount() const { return num_threads; }

		/**
		 * @brief Return the current number of queued tasks.
		 */
		std::uint64_t pendingCount() const {
			return pendingFromState(task_state.load(std::memory_order_acquire));
		}

		/**
		 * @brief Return the current number of running tasks.
		 */
		std::uint64_t activeCount() const {
			return activeFromState(task_state.load(std::memory_order_acquire));
		}
	};

	/**
	 * @brief Thread-safe retrieval of the process-wide ThreadPool singleton.
	 *        Defined in src/backend/threadpool/threadpool.cpp.
	 */
	ThreadPool& getStaticThreadPool();
}
