// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file threadPool.cpp
 * @brief Checks concurrent task execution, callable ownership, futures and shutdown.
 */

#include "../common/testHarness.h"

import isocmd.threadpool.workerGroup;
import isocmd.ops.opResults;
import isocmd.threadpool.threadpool;
import isocmd.threadpool.moveOnlyTask;

namespace isocmd_tests {

	namespace {

		// A move-constructed callable remains a live object until its destructor runs.
		// Exercise both storage paths, independently of sanitizer instrumentation.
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

		// An rvalue can invoke a noexcept copy constructor instead of a move.
		// The moved-from object must still release its ownership.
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

		// This callable fits inline, but relocating it may throw. The wrapper must
		// move its heap pointer instead, preserving its noexcept move contract.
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

				CHECK(++moves == 1);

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
	 * @brief Exercise result delivery for different task return types.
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

		// Nested task submission.
		auto nested = pool.enqueue([&] {

			return pool.enqueue([] { return 123; });

		});
		CHECK(nested.get().get() == 123);

	}

	/**
	 * @brief Check explicit error delivery and idempotent shutdown.
	 */
	static void checkResultShutdown(ThreadPool& pool) {
		auto error = pool.enqueue([] { return std::errc::io_error; });
		std::atomic<bool> finished{false};
		auto done = pool.enqueue([&] { finished = true; });
		pool.waitAllTasksCompleted();
		pool.shutdown();
		pool.shutdown();
		CHECK(error.get() == std::errc::io_error);
		done.get();
		CHECK(finished && pool.isIdle());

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
			std::array<std::atomic<bool>, 500> ran{};

			for (int i = 0; i < 500; ++i) {
				pending.push_back(pool.enqueue([i, &ran] { ran[i] = true; return i; }));
			}

			pool.shutdown();
			CHECK(pool.isIdle());

			for (int i = 0; i < 500; ++i) {
				CHECK(pending[i].wait_for(std::chrono::seconds(0)) ==
					std::future_status::ready);

				// Abandoned packaged tasks have ready, broken futures. Calling
				// get() on those is invalid in an exception-free executable.
				if (ran[i]) CHECK(pending[i].get() == i);
			}
		}

	}

	/**
	 * @brief Check ordered failure results and scope-exit waiting on early return.
	 */
	static void checkResultLifetime() {
		ThreadPool pool(2);
		std::vector<int> values;
		std::atomic<bool> lastFinished{false};
		auto run = [&] {
			WorkerGroup<int> jobs(pool, 1);
			jobs.submit([] { return 12; });
			jobs.submit([] { return -1; });
			jobs.collect([&](int value) {
				if (value >= 0) values.push_back(value);
			});
			WorkerGroup<void> remaining(pool, 1);
			remaining.submit([&] {
				std::this_thread::sleep_for(std::chrono::milliseconds(15));
				lastFinished = true;
			});
			return values.size() == 2;
		};
		CHECK(!run() && lastFinished.load());
		CHECK(values == std::vector<int>{12});
	}

	/**
	 * @brief Exercise thread pool stress and shutdown.
	 */
	void threadPool() {

		const auto child = posix::fork();
		CHECK(child >= 0);
		if (child == 0) {
			std::set_terminate([] { std::_Exit(42); });
			ThreadPool invalid(0);
			std::_Exit(0);
		}
		int status = 0;
		CHECK(posix::waitpid(child, &status, 0) == child);
		CHECK(posix::exited(status) && posix::exitStatus(status) == 42);

		for (std::size_t workers : {1, 2, 4, 8, 16}) {
			ThreadPool pool(workers);
			CHECK(pool.threadCount() == workers);

			checkConcurrentSubmission(pool);
			checkFutureTypes(pool);
			checkResultShutdown(pool);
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
		checkPendingShutdown();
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
