// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file threadPool.cpp
 * @brief Checks concurrent task execution, callable ownership, futures and shutdown.
 */

#include "../common/testHarness.h"

import isocmd.backend.threadpool.workerGroup;
import isocmd.backend.ops.shared.results;
import isocmd.backend.threadpool.threadpool;
import isocmd.backend.threadpool.moveOnlyTask;

namespace isocmd_tests {
	namespace {
		/**
		 * A move-constructed callable remains a live object until its destructor runs.
		 * Exercise both storage paths, independently of sanitizer instrumentation.
		 */
		template <std::size_t Padding>
		struct LifetimeCallable {
			int& alive;
			int& calls;
			std::array<std::byte, Padding> padding{};

			/**
			 * @brief Track construction and destruction of a callable with the selected storage size.
			 */
			LifetimeCallable(int& a, int& c) noexcept : alive(a), calls(c) {
				++alive;
			}

			/**
			 * @brief Track construction and destruction of a callable with the selected storage size.
			 */
			LifetimeCallable(LifetimeCallable&& other) noexcept
				: alive(other.alive), calls(other.calls) {
				++alive;
			}

			/**
			 * @brief Disallow copy construction of this LifetimeCallable instance.
			 */
			LifetimeCallable(const LifetimeCallable&) = delete;

			/**
			 * @brief Decrement the fixture's count of live callable instances.
			 */
			~LifetimeCallable() {
				--alive;
			}

			/**
			 * @brief Run the test callable and record the invocation.
			 */
			void operator()() {
				++calls;
			}
		};

		/**
		 * An rvalue can invoke a noexcept copy constructor instead of a move.
		 * The moved-from object must still release its ownership.
		 */
		struct CopyOnlyCallable {
			std::shared_ptr<int> owner;

			/**
			 * @brief Provide a copyable callable that shares its invocation counter.
			 */
			explicit CopyOnlyCallable(const std::shared_ptr<int>& p) : owner(p) {}

			/**
			 * @brief Provide a copyable callable that shares its invocation counter.
			 */
			CopyOnlyCallable(const CopyOnlyCallable&) noexcept = default;

			/**
			 * @brief Run the test callable and record the invocation.
			 */
			void operator()() {
				++*owner;
			}
		};

		/**
		 * This callable fits inline, but relocating it may throw. The wrapper must
		 * move its heap pointer instead, preserving its noexcept move contract.
		 */
		struct ThrowingMoveCallable {
			int& moves;

			/**
			 * @brief Detect an unexpected additional relocation of the stored callable.
			 */
			explicit ThrowingMoveCallable(int& n) : moves(n) {}

			/**
			 * @brief Detect an unexpected additional relocation of the stored callable.
			 */
			ThrowingMoveCallable(ThrowingMoveCallable&& other) : moves(other.moves) {
				if (++moves > 1) {
					throw std::runtime_error("unexpected callable relocation");
				}
			}

			/**
			 * @brief Run the test callable and record the invocation.
			 */
			void operator()() {}
		};

		/**
		 * @brief Check the callable's live instance count through moves, invocation and reset.
		 */
		template <std::size_t Padding>
		void checkTaskLifetime() {
			int alive = 0, calls = 0;
			{
				MoveOnlyTask first{LifetimeCallable<Padding>{alive, calls}};
				CHECK(alive == 1);
				MoveOnlyTask second(std::move(first));
				CHECK(!first && second && alive == 1);
				MoveOnlyTask third{LifetimeCallable<Padding>{alive, calls}};
				CHECK(alive == 2);
				third = std::move(second);
				CHECK(!second && third && alive == 1);
				third();
				CHECK(calls == 1);
				third.reset();
				CHECK(!third && alive == 0);
				third.reset();
			}
			CHECK(alive == 0);
		}
	} // namespace

	/**
	 * @brief Exercise move-only task ownership and lifetime.
	 */
	void taskLifetime() {
		checkTaskLifetime<1>();   // inline storage
		checkTaskLifetime<256>(); // heap storage

		auto owner = std::make_shared<int>(0);
		{
			MoveOnlyTask first{CopyOnlyCallable{owner}};
			CHECK(owner.use_count() == 2);
			MoveOnlyTask second(std::move(first));
			CHECK(!first && owner.use_count() == 2);
			MoveOnlyTask third;
			third = std::move(second);
			CHECK(!second && owner.use_count() == 2);
			third();
			CHECK(*owner == 1);
		}
		CHECK(owner.use_count() == 1);

		int moves = 0;
		MoveOnlyTask first{ThrowingMoveCallable{moves}};
		MoveOnlyTask second(std::move(first));
		CHECK(!first && second && moves == 1);
		first = std::move(second);
		CHECK(first && !second && moves == 1);

		// Reproduce the const-vector capture pattern in executeFileOperations.
		const std::vector<int> indices{1, 2, 3};
		ThreadPool pool(2);
		for (int i = 0; i < 64; ++i) {
			pool.enqueue([indices] { CHECK(indices.size() == 3 && indices[2] == 3); }).get();
		}
		pool.shutdown();
	}

	/**
	 * @brief Verify that concurrent producers execute each submitted job exactly once.
	 */
	static void checkConcurrentSubmission(ThreadPool& pool) {
		constexpr int producers = 4, perProducer = 2000;

		std::vector<std::atomic<int>> visits(producers * perProducer);
		std::vector<std::vector<std::future<int>>> futures(producers);
		std::vector<std::jthread> submitters;

		for (int p = 0; p < producers; ++p) {
			submitters.emplace_back([&, p] {
				for (int j = 0; j < perProducer; ++j) {
					int id = p * perProducer + j;
					futures[p].push_back(pool.enqueue([&, id] {
						++visits[id];
						return id;
					}));
				}
			});
		}

		submitters.clear(); // jthread joins
		pool.waitAllTasksCompleted();

		for (int p = 0; p < producers; ++p) {
			for (int j = 0; j < perProducer; ++j) {
				int id = p * perProducer + j;
				CHECK(futures[p][j].get() == id &&
					visits[id].load() == 1);
			}
		}

		CHECK(pool.isIdle() &&
			pool.pendingCount() == 0 &&
			pool.activeCount() == 0);
	}

	/**
	 * @brief Exercise result and exception delivery for different task return types.
	 */
	static void checkFutureTypes(ThreadPool& pool) {
		// Transfer a move-only argument to a bound callable.
		CHECK(pool.enqueue(
			[p = std::make_unique<int>(42)]() mutable {
				auto consume = [](std::unique_ptr<int> value) { return *value; };
				return consume(std::move(p));
			}).get() == 42);

		// Move-only callable captures.
		CHECK(pool.enqueue(
			[p = std::make_unique<int>(17)] {
				return *p;
			}).get() == 17);

		// Reference-returning futures.
		int value = 5;
		CHECK(&pool.enqueue([&]() -> int& {
			return value;
		}).get() == &value);

		// Void-returning futures.
		pool.enqueue([&] { value = 9; }).get();
		CHECK(value == 9);
		pool.enqueue([p = std::make_unique<int>(11), &value] { value = *p; }).get();
		CHECK(value == 11);

		// Index-vector futures support move-only captures.
		auto indices = pool.enqueue([p = std::make_unique<std::size_t>(17)] {
			return std::vector<std::size_t>{*p, 42};
		});
		CHECK((indices.get() == std::vector<std::size_t>{17, 42}));
		auto failedIndices = pool.enqueue([]() -> std::vector<std::size_t> {
			throw std::runtime_error("index failure");
		}).share();
		bool indexFailure = false;
		try {
			failedIndices.get();
		} catch (const std::runtime_error& e) {
			indexFailure = std::string_view(e.what()) == "index failure";
		}
		CHECK(indexFailure);

		// Nested task submission.
		auto nested = pool.enqueue([&] {
			return pool.enqueue([] { return 123; });
		});
		CHECK(nested.get().get() == 123);
	}

	/**
	 * @brief Check future exceptions and repeated shutdown after workers finish.
	 */
	static void checkExceptionShutdown(ThreadPool& pool) {
		// Exception propagation for non-void and void futures.
		auto err = pool.enqueue([]() -> int {
			throw std::runtime_error("test exception");
		});

		auto voidErr = pool.enqueue([] {
			throw std::logic_error("void exception");
		});

		// Ensure both exceptions have been published before shutdown.
		err.wait();
		voidErr.wait();

		pool.waitAllTasksCompleted();

		// Join workers before inspecting exception objects to avoid
		// suspected TSan false positives in libstdc++ exception_ptr
		// reference counting during concurrent promise destruction.
		pool.shutdown();

		// Verify repeated shutdown is safe.
		pool.shutdown();

		bool thrown = false;
		try {
			(void)err.get();
		} catch (const std::runtime_error& e) {
			thrown = std::string_view(e.what()) == "test exception";
		}
		CHECK(thrown);

		thrown = false;
		try {
			voidErr.get();
		} catch (const std::logic_error& e) {
			thrown = std::string_view(e.what()) == "void exception";
		}
		CHECK(thrown);

		CHECK(pool.isIdle());
	}

	/**
	 * @brief Check that queued futures become ready or broken when the pool stops.
	 */
	static void checkPendingShutdown() {
		// After shutdown all queued futures must be either completed or broken,
		// never left waiting indefinitely. Running work may finish before STOP_BIT.
		for (int round = 0; round < 20; ++round) {
			ThreadPool pool(2);
			std::vector<std::future<int>> pending;

			for (int i = 0; i < 500; ++i) {
				pending.push_back(pool.enqueue([i] { return i; }));
			}

			pool.shutdown();
			CHECK(pool.isIdle());

			for (int i = 0; i < 500; ++i) {
				CHECK(pending[i].wait_for(std::chrono::seconds(0)) ==
					std::future_status::ready);

				try {
					CHECK(pending[i].get() == i);
				} catch (const std::future_error& e) {
					CHECK(e.code() ==
						std::make_error_code(std::future_errc::broken_promise));
				}
			}
		}
	}

	/** @brief Idle after shutdown implies abandoned futures are ready. */
	static void checkShutdownIdlePublication() {
		ThreadPool pool(1);
		std::promise<void> release;
		auto gate = release.get_future();
		std::promise<void> started;
		auto running = pool.enqueue([&] { started.set_value(); gate.wait(); });
		started.get_future().wait();
		std::vector<std::future<void>> queued;
		for (int i = 0; i < 128; ++i) {
			queued.push_back(pool.enqueue([] {}));
		}
		auto waiter = std::async(std::launch::async, [&] {
			pool.waitAllTasksCompleted();
			for (auto& job : queued) {
				CHECK(job.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
			}
		});
		auto stopper = std::async(std::launch::async, [&] { pool.shutdown(); });
		release.set_value();
		stopper.get();
		waiter.get();
		running.get();
	}

	/**
	 * @brief Check that later jobs finish before a collection error escapes the worker scope.
	 */
	static void checkResultLifetime() {
		ThreadPool pool(2);
		std::vector<int> values;
		std::atomic<bool> lastFinished{false};
		bool caught = false;
		try {
			WorkerGroup<int> jobs(pool, 1);
			jobs.submit([] { return 12; });
			jobs.submit([]() -> int { throw std::runtime_error("middle"); });
			jobs.submit([&] {
				std::this_thread::sleep_for(std::chrono::milliseconds(15));
				lastFinished = true;
				return 34;
			});
			jobs.collect([&](int value) { values.push_back(value); });
		} catch (const std::runtime_error& e) {
			caught = std::string_view(e.what()) == "middle";
		}
		CHECK(caught && lastFinished.load());
		CHECK(values == std::vector<int>{12});
	}

	/** @brief Prove a resized pool runs the requested number of jobs simultaneously. */
	static void checkWorkerCount(ThreadPool& pool, std::size_t count) {
		std::latch started(static_cast<std::ptrdiff_t>(count));
		std::latch release(1);
		std::vector<std::future<void>> jobs;
		for (std::size_t i = 0; i < count; ++i) {
			jobs.push_back(pool.enqueue([&] { started.count_down(); release.wait(); }));
		}
		started.wait();
		const auto active = pool.activeCount();
		release.count_down();
		for (auto& job : jobs) {
			job.get();
		}
		pool.waitAllTasksCompleted();
		CHECK(active == count);
		CHECK(pool.threadCount() == count);
	}

	/** @brief An idle observer must not consume the wake needed by a second worker. */
	static void checkIdleObserver() {
		ThreadPool pool(2);
		std::latch started(1), release(1), observing(1);
		auto first = pool.enqueue([&] { started.count_down(); release.wait(); });
		started.wait();
		auto observer = std::async(std::launch::async, [&] {
			observing.count_down();
			pool.waitAllTasksCompleted();
		});
		observing.wait();
		int completed = 0;
		while (completed < 64) {
			auto job = pool.enqueue([i = completed] { return i; });
			if (job.wait_for(std::chrono::seconds(5)) != std::future_status::ready || job.get() != completed) {
				break;
			}
			++completed;
		}
		const auto status = observer.wait_for(std::chrono::seconds(0));
		release.count_down();
		first.get();
		observer.get();
		CHECK(completed == 64);
		CHECK(status == std::future_status::timeout);
		CHECK(pool.isIdle());
	}

	/** @brief Shrink while all workers are busy; no running or queued work may be lost. */
	static void checkBusyShrink() {
		ThreadPool pool(4);
		std::latch started(4), release(1);
		std::vector<std::future<void>> running;
		for (int i = 0; i < 4; ++i) {
			running.push_back(pool.enqueue([&] { started.count_down(); release.wait(); }));
		}
		started.wait();
		pool.resize(1);
		const auto active = pool.activeCount();
		const auto limit = pool.threadCount();
		const auto joinedWhileBusy = pool.reapRetiredWorkers();
		std::vector<std::future<std::uint64_t>> queued;
		for (int i = 0; i < 128; ++i) {
			queued.push_back(pool.enqueue([&] { return pool.activeCount(); }));
		}
		release.count_down();
		for (auto& job : running) {
			job.get();
		}
		CHECK(active == 4 && limit == 1);
		CHECK(joinedWhileBusy == 0);
		for (auto& job : queued) {
			CHECK(job.get() == 1);
		}
		pool.waitAllTasksCompleted();
		CHECK(pool.isIdle());

		// Idle can precede the last worker marking its slot retired.
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		std::size_t joined = 0;
		while (joined < 3 && std::chrono::steady_clock::now() < deadline) {
			joined += pool.reapRetiredWorkers();
			std::this_thread::yield();
		}
		CHECK(joined == 3);
		CHECK(pool.reapRetiredWorkers() == 0);
		pool.resize(4);
		checkWorkerCount(pool, 4);
	}

	/** @brief Growing a busy pool lets queued jobs start without waiting for the old worker. */
	static void checkBusyGrowth() {
		ThreadPool pool(1);
		std::latch started(1), release(1), added(2);
		auto first = pool.enqueue([&] { started.count_down(); release.wait(); });
		started.wait();
		auto second = pool.enqueue([&] { added.count_down(); release.wait(); });
		auto third = pool.enqueue([&] { added.count_down(); release.wait(); });
		pool.resize(3);
		added.wait();
		const auto active = pool.activeCount();
		release.count_down();
		first.get();
		second.get();
		third.get();
		CHECK(active == 3 && pool.threadCount() == 3);
	}

	/** @brief Resize repeatedly during concurrent submissions and exercise idle shrink/grow. */
	static void checkLiveResize() {
		ThreadPool pool(2);
		checkWorkerCount(pool, 2);
		pool.resize(8);
		checkWorkerCount(pool, 8);
		pool.resize(1);
		checkWorkerCount(pool, 1);
		auto submit = std::async(std::launch::async, [&] { checkConcurrentSubmission(pool); });
		for (int round = 0; round < 40; ++round) {
			pool.resize(1 + static_cast<std::size_t>(round % 8));
		}
		submit.get();
		checkWorkerCount(pool, 8);
		bool rejected = false;
		try {
			pool.resize(0);
		} catch (const std::invalid_argument&) {
			rejected = true;
		}
		CHECK(rejected && pool.threadCount() == 8);
		checkBusyShrink();
		checkBusyGrowth();
	}

	/** @brief Race growth and shutdown while an already-running task throws. */
	static void checkResizeShutdown() {
		for (int round = 0; round < 16; ++round) {
			ThreadPool pool(2);
			std::latch ready(3), start(1);
			auto job = pool.enqueue([&] {
				ready.count_down();
				start.wait();
				throw std::runtime_error("active task");
			});
			auto resize = std::async(std::launch::async, [&] {
				ready.count_down();
				start.wait();
				try {
					pool.resize(round % 2 ? 1 : 5);
				} catch (const std::logic_error& e) {
					CHECK(std::string_view(e.what()).contains("shutdown"));
				}
			});
			std::jthread stop([&] {
				ready.count_down();
				start.wait();
				pool.shutdown();
			});
			ready.wait();
			start.count_down();
			stop.join();
			resize.get();
			CHECK(pool.isIdle());
			bool propagated = false;
			try {
				job.get();
			} catch (const std::runtime_error& e) {
				propagated = std::string_view(e.what()) == "active task";
			}
			CHECK(propagated);
			bool rejected = false;
			try {
				pool.resize(1);
			} catch (const std::logic_error&) {
				rejected = true;
			}
			CHECK(rejected);
		}
	}

	/**
	 * @brief Exercise thread pool stress and shutdown.
	 */
	void threadPool() {
		bool rejected = false;
		try {
			ThreadPool invalid(0);
		} catch (const std::invalid_argument&) {
			rejected = true;
		}
		CHECK(rejected);

		for (std::size_t workers : {1, 2, 4, 8, 16}) {
			ThreadPool pool(workers);
			CHECK(pool.threadCount() == workers);

			checkConcurrentSubmission(pool);
			checkFutureTypes(pool);
			checkExceptionShutdown(pool);
		}

		// Two independent queues with overlapping submitter lifetimes. One
		// queue is repeatedly destroyed while the other keeps its slots.
		{
			ThreadPool persistent(3);
			for (int round = 0; round < 3; ++round) {
				auto submit = std::async(std::launch::async, [&] { checkConcurrentSubmission(persistent); });
				ThreadPool temporary(2);
				checkConcurrentSubmission(temporary);
				submit.get();
			}
		}
		checkIdleObserver();
		checkLiveResize();
		checkResizeShutdown();
		checkPendingShutdown();
		checkShutdownIdlePublication();
		checkResultLifetime();

		ThreadPool pool(2);
		OperationBatchResults results;
		{
			WorkerGroup<void> batch(pool, 4);
			batch.submit([&] { ++results.completedTasks; });
			batch.submit([&] { ++results.failedTasks; });
			batch.submit([&] { ++results.skippedTasks; });
			batch.submit([&] { ++results.cancelledTasks; });
		}
		const auto counts = results.snapshot();
		CHECK(counts.successful == 1 && counts.failed == 1 &&
			counts.skipped == 1 && counts.cancelled == 1);
	}
} // namespace isocmd_tests
