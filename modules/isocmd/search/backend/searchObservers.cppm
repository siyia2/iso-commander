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
 */
struct SearchObservers {
	std::function<void(std::size_t)> progress{};
	std::function<void(std::string_view, std::string_view)> error{};
	std::function<void()> cancelled{};
};

} // extern "C++"
