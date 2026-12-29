// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file threadpool.cpp
 * @brief Thread pool scheduling, worker execution and shutdown.
 */

module isocmd.backend.threadpool.threadpool;

import std;
import isocmd.backend.threadpool.threadCaps;
import isocmd.backend.threadpool.moveOnlyTask;

/**
 * A slot belongs to the queue and is borrowed for one operation. Each slot
 * keeps its own retired list, so no thread-local destructors, global registry
 * or orphan handoff are needed. Slots are never unlinked until pool teardown.
 */
/** @brief Keep the FIFO link separate from the reclamation list used after removal. */
struct ThreadPool::TaskQueue::Node {
	MoveOnlyTask data;
	std::atomic<Node*> next{nullptr};
	Node* retiredNext = nullptr;
};

/** @brief Protect two adjacent queue nodes and retain removed nodes until safe to free. */
struct ThreadPool::TaskQueue::Slot {
	Slot* next = nullptr;
	std::atomic<bool> busy{true};
	std::atomic<Node*> current{nullptr}, successor{nullptr};
	Node* retired = nullptr;
	std::size_t count = 0;

	/**
	 * @brief Test whether this hazard slot currently references the specified queue node.
	 */
	bool protects(Node* node) const { return current.load() == node || successor.load() == node; }

	/**
	 * @brief Defer reclamation of an unlinked node and periodically free unprotected nodes.
	 */
	void retire(Node* node, Slot* all) {
		node->retiredNext = retired;
		retired = node;
		if (++count < 128) {
			return;
		}

		// Only the slot owner touches retiredNext. Other readers may still
		// access the queue link, so that link stays intact until deletion.
		auto link = &retired;
		while (auto item = *link) {
			auto slot = all;
			while (slot && !slot->protects(item)) {
				slot = slot->next;
			}
			if (slot) {
				link = &item->retiredNext;
			} else {
				*link = item->retiredNext;
				delete item;
				--count;
			}
		}
	}
};

/** @brief Borrow a hazard slot for one operation and release it on scope exit. */
struct ThreadPool::TaskQueue::Guard {
	Slot* slot;

	/**
	 * @brief Borrow an idle hazard slot or publish a new slot in the queue.
	 */
	explicit Guard(TaskQueue& queue) {
		for (slot = queue.slots.load(); slot; slot = slot->next) {
			if (!slot->busy.load(std::memory_order_relaxed) && !slot->busy.exchange(true)) {
				return;
			}
		}
		slot = new Slot;
		slot->next = queue.slots.load();
		while (!queue.slots.compare_exchange_weak(slot->next, slot)) {
		}
	}

	/**
	 * @brief Clear both hazard pointers before making the slot available for reuse.
	 */
	~Guard() {
		slot->successor.store(nullptr);
		slot->current.store(nullptr);
		slot->busy.store(false);
	}

	Guard(const Guard&) = delete;
	Guard& operator=(const Guard&) = delete;

	/**
	 * Publication, validation, unlink and reclamation scans participate in
	 * a single sequentially consistent order. Only dereference after validation.
	 */
	/**
	 * @brief Publish a hazard pointer and retry until the queue root is stable.
	 */
	Node* protect(const std::atomic<Node*>& root) {
		Node* node;
		do {
			node = root.load();
			slot->current.store(node);
		} while (node != root.load());
		return node;
	}
};

/**
 * @brief Initialize the FIFO with a shared dummy head and tail node.
 */
ThreadPool::TaskQueue::TaskQueue() : head(new Node), tail(head.load()) {
}

/**
 * @brief Reclaim live and retired nodes after all queue users have stopped.
 */
ThreadPool::TaskQueue::~TaskQueue() {
	// All workers and submitters have finished.
	for (auto node = head.load(); node;) {
		auto next = node->next.load();
		delete node;
		node = next;
	}
	for (auto slot = slots.load(); slot;) {
		auto next = slot->next;
		while (auto item = slot->retired) {
			slot->retired = item->retiredNext;
			delete item;
		}
		delete slot;
		slot = next;
	}
}

/**
 * @brief Link a prepared job at the tail, helping advance a lagging tail pointer.
 */
void ThreadPool::TaskQueue::enqueuePrepared(MoveOnlyTask&& value) {
	Guard guard(*this);
	auto node = new Node{std::move(value)};
	for (;;) {
		auto last = guard.protect(tail);
		Node* next = nullptr;
		if (last->next.compare_exchange_strong(next, node)) {
			tail.compare_exchange_strong(last, node);
			return;
		}
		tail.compare_exchange_strong(last, next);
	}
}

/**
 * @brief Claim the next job while protecting both queue nodes and return false for an empty queue.
 */
bool ThreadPool::TaskQueue::dequeue(MoveOnlyTask& result) {
	Guard guard(*this);
	for (;;) {
		auto first = guard.protect(head);
		auto last = tail.load();
		auto next = first->next.load();
		guard.slot->successor.store(next);
		if (first != head.load()) {
			continue;
		}
		if (!next) {
			return false;
		}
		if (first == last) {
			tail.compare_exchange_strong(last, next);
		} else if (head.compare_exchange_strong(first, next)) {
			result = std::move(next->data);
			guard.slot->retire(first, slots.load());
			return true;
		}
	}
}

/**
 * @brief Publishes an already type-erased task and wakes a worker.
 *
 * Kept out of enqueue() so its callable-specific instantiations do not each
 * compile the lock-free queue insertion and atomic notification machinery.
 */
void ThreadPool::submitTask(MoveOnlyTask task) {
	task_queue.enqueuePrepared(std::move(task));
	const auto prev = task_state.fetch_add(PENDING_ONE, std::memory_order_release);
	// Already active or previously signalled workers can cover a full pool.
	if (activeFromState(prev) + std::uint64_t{pendingFromState(prev)} < limitFromState(prev)) {
		workEpoch.fetch_add(2, std::memory_order_release);
		workEpoch.notify_one();
	}
}

/** @brief Make every sleeping worker recheck the limit after resizing. */
void ThreadPool::wakeAllWorkers() {
	workEpoch.fetch_add(2, std::memory_order_release);
	workEpoch.notify_all();
}

/**
 * @brief Executes one dequeued task and releases its "active" slot.
 *
 * Runs @p task, swallowing any exception (tasks submitted through
 * enqueue() already route exceptions into their future, so nothing
 * should escape; this keeps a stray throw from killing a worker thread).
 * Afterwards the active counter in @c task_state is decremented, and if
 * that left the pool with no active and no pending work, all waiters
 * (e.g. in waitAllTasksCompleted()) are woken.
 *
 * @param task The task to run; may be empty, in which case only the
 *             counter bookkeeping is performed.
 * @pre The caller has already moved one unit from "pending" to "active"
 *      in @c task_state for this task.
 */
void ThreadPool::runTask(MoveOnlyTask &task) {
	if (task) {
		try {
			task();
		} catch (...) {
		}
	}

	std::uint64_t prev = task_state.fetch_sub(ACTIVE_ONE, std::memory_order_acq_rel);

	if (activeFromState(prev) == 1 && pendingFromState(prev) == 0) {
		task_state.notify_all();
	}
}

/**
 * @brief Retire an excess worker, unless a concurrent resize has re-enabled it.
 */
bool ThreadPool::retireWorker(std::size_t index) {
	std::lock_guard lock(workerMutex);
	const auto state = task_state.load(std::memory_order_acquire);
	if (index < limitFromState(state)) {
		return false;
	}
	workers[index].running = false;
	// A retiring worker may have consumed a wake or freed capacity after a shrink.
	wakeAllWorkers();
	return true;
}

/**
 * @brief Claim work while below the current limit; retire excess workers between jobs.
 *
 * The packed limit participates in the claim CAS, so a resize cannot race a
 * successful claim using an obsolete limit. Running jobs are never interrupted.
 */
void ThreadPool::workerThread(std::size_t index) {
	while (true) {
		// Snapshot before checking the predicate so a racing wake cannot be lost.
		const auto epoch = workEpoch.load(std::memory_order_acquire);
		std::uint64_t current_state = task_state.load(std::memory_order_acquire);
		if (stopFromState(current_state)) {
			return;
		}
		const auto limit = limitFromState(current_state);
		if (index >= limit) {
			if (retireWorker(index)) {
				return;
			}
			continue;
		}
		if (pendingFromState(current_state) == 0 || activeFromState(current_state) >= limit) {
			workEpoch.wait(epoch, std::memory_order_relaxed);
			continue;
		}

		std::uint64_t expected = current_state;
		std::uint64_t desired = current_state - PENDING_ONE + ACTIVE_ONE;

		if (!task_state.compare_exchange_weak(expected, desired, std::memory_order_acq_rel,
				std::memory_order_relaxed)) {
#if defined(__x86_64__) || defined(_M_X64)
			__builtin_ia32_pause();
#else
			std::this_thread::yield();
#endif
			continue;
		}

		MoveOnlyTask task;
		if (task_queue.dequeue(task)) {
			runTask(task);
		} else {
			std::uint64_t prev =
				task_state.fetch_add(PENDING_ONE - ACTIVE_ONE, std::memory_order_acq_rel);
			if (activeFromState(prev) == 1 && pendingFromState(prev) == 0) {
				task_state.notify_all();
			}
			std::this_thread::yield();
		}
	}
}

/** @brief Update the limit atomically with respect to job claims and completion. */
void ThreadPool::publishLimit(std::size_t n) {
	auto state = task_state.load(std::memory_order_acquire);
	while (!task_state.compare_exchange_weak(state,
		(state & ~LIMIT_MASK) | (std::uint64_t(n) << LIMIT_SHIFT),
		std::memory_order_acq_rel, std::memory_order_relaxed)) {
	}
	wakeAllWorkers();
}

/** @brief Collect workers that have committed to retirement, skipping busy slots. */
std::size_t ThreadPool::reapRetiredWorkers() {
	std::lock_guard owner(lifecycleMutex);
	return reapRetiredLocked();
}

/** @brief Join retired handles with lifecycle ownership held throughout the traversal. */
std::size_t ThreadPool::reapRetiredLocked() {
	std::unique_lock lock(workerMutex);
	std::size_t joined = 0;
	for (auto& worker : workers) {
		if (!worker.running && worker.thread.joinable()) {
			// Only the owner changes handles. Other workers can retire during the join.
			lock.unlock();
			worker.thread.join();
			lock.lock();
			++joined;
		}
	}
	return joined;
}

/**
 * @brief Start missing workers before publishing growth; shrink without joining active workers.
 */
void ThreadPool::resize(std::size_t n) {
	if (n == 0 || n > (LIMIT_MASK >> LIMIT_SHIFT)) {
		throw std::invalid_argument("ThreadPool: worker count out of range");
	}
	std::lock_guard owner(lifecycleMutex);
	reapRetiredLocked();
	std::lock_guard lock(workerMutex);
	if (stopFromState(task_state.load(std::memory_order_acquire))) {
		throw std::logic_error("ThreadPool: cannot resize after shutdown");
	}
	if (n > workers.size()) {
		workers.resize(n);
	}
	for (std::size_t i = 0; i < n; ++i) {
		auto& worker = workers[i];
		if (!worker.running) {
			if (worker.thread.joinable()) {
				worker.thread.join();
			}
			worker.thread = std::thread(&ThreadPool::workerThread, this, i);
			worker.running = true;
		}
	}
	// Newly started workers above the old limit recheck it under workerMutex.
	// If creation threw, they retire instead and the previous limit is unchanged.
	publishLimit(n);
}

/** @brief Start the initial workers, joining partial construction on failure. */
ThreadPool::ThreadPool(std::size_t n) {
	try {
		resize(n);
	} catch (...) {
		shutdown();
		throw;
	}
}

/**
 * @brief Stops the pool: calls shutdown(), joining all workers.
 */
ThreadPool::~ThreadPool() {
	shutdown();
}

/**
 * @brief Blocks until no task is pending or running.
 *
 * Sleeps on @c task_state.wait() and re-evaluates after each notification.
 * Does not stop the pool; new tasks may still be enqueued afterwards.
 *
 * @note Returns once the pool is idle at the moment of the check; tasks
 *       enqueued concurrently by other threads may still arrive later.
 */
void ThreadPool::waitAllTasksCompleted() {
	std::uint64_t current_state = task_state.load(std::memory_order_acquire);
	while (pendingFromState(current_state) != 0 || activeFromState(current_state) != 0) {
		task_state.wait(current_state, std::memory_order_relaxed);
		current_state = task_state.load(std::memory_order_acquire);
	}
}

/**
 * @brief Stops all workers and discards tasks that never started.
 *
 * Sets the stop bit in @c task_state and wakes every parked worker, then
 * joins them. Tasks already running finish; tasks still queued are
 * dequeued and dropped (their pending count is subtracted), so their
 * futures become ready with broken_promise. Concurrent lifecycle calls are serialized.
 */
void ThreadPool::shutdown() {
	std::lock_guard owner(lifecycleMutex);
	task_state.fetch_or(STOP_BIT, std::memory_order_release);
	// Reserve bit zero for shutdown so even an epoch wrap cannot hide it.
	workEpoch.fetch_or(1, std::memory_order_release);
	workEpoch.notify_all();

	for (auto& worker : workers) {
		if (worker.thread.joinable()) {
			worker.thread.join();
		}
	}

	MoveOnlyTask abandoned_task;
	while (task_queue.dequeue(abandoned_task)) {
		abandoned_task.reset(); // Publish broken_promise before declaring idle.
		task_state.fetch_sub(PENDING_ONE, std::memory_order_acq_rel);
	}
	task_state.notify_all();
}

/** @brief Bound the requested worker limit by the reported hardware concurrency. */
static std::size_t effectiveWorkerCount(std::size_t cap) {
	return std::min(static_cast<std::size_t>(std::max(2u, std::thread::hardware_concurrency())), cap);
}

/** @brief Lazily initialize at the requested limit, otherwise use the startup setting. */
static ThreadPool& sharedPool(std::optional<std::size_t> initial = std::nullopt) {
	static ThreadPool instance(effectiveWorkerCount(initial.value_or(GlobalThreadCaps::MAX_USEFUL_THREADS.load(std::memory_order_relaxed))));
	return instance;
}

/** @brief Return the stable process-wide pool, valid until program exit. */
ThreadPool& getStaticThreadPool() {
	return sharedPool();
}

/** @brief Try to apply the hardware-capped limit without destroying the shared queue. */
bool tryResizeStaticThreadPool(std::size_t cap) {
	try {
		auto& pool = sharedPool(cap);
		const auto target = effectiveWorkerCount(cap);
		if (target != pool.threadCount()) {
			pool.resize(target);
		}
		return true;
	} catch (const std::exception&) {
		return false;
	}
}
