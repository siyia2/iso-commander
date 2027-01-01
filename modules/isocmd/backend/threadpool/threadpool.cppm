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
	 * @brief Runs submitted jobs on a resizable set of worker threads.
	 *
	 * enqueue() returns a future: the caller can wait for the result or receive
	 * an exception thrown by the job. The destructor shuts down the pool.
	 *
	 * A single atomic 64-bit state tracks pending jobs (bits 63–32), the shutdown
	 * flag (bit 31), worker limit (bits 30–16) and running jobs (bits 15–0).
	 * Publishing a new limit or shutdown flag wakes waiting workers without
	 * losing either count. Workers above the limit retire between jobs.
	 * Workers wait when no work is pending and are notified on submission or shutdown.
	 * Concurrent producers are supported while the pool is running. The owner
	 * must stop and join producers before shutdown. Lifecycle calls serialize
	 * internally and must not originate from a pool worker. No submission is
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
		alignas(64) std::atomic<std::uint64_t> task_state{0};

		/** @brief Worker wait word, incremented by two with bit zero reserved for shutdown. */
		std::atomic<std::uint32_t> workEpoch{0};
		/** @brief Wake all workers after a limit change or retirement. */
		void wakeAllWorkers();

		static constexpr std::uint64_t PENDING_ONE = std::uint64_t(1) << 32;
		static constexpr std::uint64_t ACTIVE_ONE  = std::uint64_t(1);
		static constexpr std::uint64_t STOP_BIT    = std::uint64_t(1) << 31;
		static constexpr unsigned LIMIT_SHIFT = 16;
		static constexpr std::uint64_t ACTIVE_MASK = (std::uint64_t(1) << LIMIT_SHIFT) - 1;
		static constexpr std::uint64_t LIMIT_MASK = STOP_BIT - 1 - ACTIVE_MASK;

		/** @brief Worker slot retained until its thread can be joined safely. */
		struct Worker {
			std::thread thread;
			bool running = false;
		};
		/** @brief Serialize slot reuse with retirement, never task execution. */
		std::mutex workerMutex;
		/** @brief Serialize owner calls without blocking workers that need to retire. */
		std::mutex lifecycleMutex;
		/**
		 * @brief Join retired workers and return the number of handles collected.
		 * @pre The caller holds lifecycleMutex and leaves workerMutex unlocked.
		 * The join releases the slot lock so other workers can retire.
		 */
		std::size_t reapRetiredLocked();
		std::vector<Worker> workers;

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

		/** @brief Extract the current worker limit from the packed state. */
		static std::size_t limitFromState(std::uint64_t s) noexcept {
			return static_cast<std::size_t>((s & LIMIT_MASK) >> LIMIT_SHIFT);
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
		 * @brief Claim queued tasks until shutdown, waiting on workEpoch when idle.
		 */
		void workerThread(std::size_t index);

		/** @brief Retire a worker unless its slot has been re-enabled by a resize. */
		bool retireWorker(std::size_t index);

		/** @brief Publish the new limit without modifying task credits or the shutdown bit. */
		void publishLimit(std::size_t n);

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
		 * @brief Change the worker limit without cancelling running or queued jobs.
		 * @pre Not called by a worker. Throws logic_error if shutdown won the race.
		 * @note Excess workers retire after their current job; failed growth preserves the prior limit.
		 */
		void resize(std::size_t n);

		/**
		 * @brief Join retired workers and return the number of handles collected.
		 * @pre Not called by a worker.
		 */
		std::size_t reapRetiredWorkers();

		/**
		 * @brief Blocks until no task is pending or running.
		 */
		void waitAllTasksCompleted();

		/**
		 * @brief Stops all workers and discards tasks that never started.
		 * @pre No concurrent producers. Caller is not a pool worker.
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
		 * @brief Return the current worker limit (retiring workers may still finish a job).
		 */
		std::size_t threadCount() const { return limitFromState(task_state.load(std::memory_order_acquire)); }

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

	/** @brief Apply a hardware-capped worker limit; return false if growth fails. */
	bool tryResizeStaticThreadPool(std::size_t cap);
}
