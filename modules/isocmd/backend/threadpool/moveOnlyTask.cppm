// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file moveOnlyTask.cppm
 * @brief Move-only callable storage for queued worker tasks.
 */

export module isocmd.backend.threadpool.moveOnlyTask;

import std;

/**
 * @brief Queue nodes may be empty. Preserve safe invocation and explicit reset.
 */
export class MoveOnlyTask {
	std::move_only_function<void()> job;

public:
	/**
	 * @brief Create an empty task with no callable.
	 */
	MoveOnlyTask() noexcept = default;

	/**
	 * @brief Transfer the stored job into a new task.
	 */
	MoveOnlyTask(MoveOnlyTask&&) noexcept = default;

	/**
	 * @brief Transfer the callable from another task, releasing the current one.
	 */
	MoveOnlyTask& operator=(MoveOnlyTask&&) noexcept = default;

	/**
	 * @brief Store a callable in a movable task for deferred execution.
	 */
	template <class F>
		requires(!std::is_same_v<std::decay_t<F>, MoveOnlyTask>)
	MoveOnlyTask(F&& f) : job(std::forward<F>(f)) {
	}

	/**
	 * @brief Invoke the stored job if the task is nonempty.
	 */
	void operator()() {
		if (job) {
			job();
		}
	}

	/**
	 * @brief Test whether the task holds a callable.
	 */
	explicit operator bool() const noexcept { return bool(job); }

	/**
	 * @brief Release the stored callable and leave the task empty.
	 */
	void reset() noexcept {
		job = nullptr;
	}
};
