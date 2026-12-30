// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file terminalSync.cpp
 * @brief Emits test-only PTY synchronization markers at editor and pause boundaries.
 */

/** GCC 15.2 on Alpine crashes loading module declarations in the ppoll shim. */
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <exception>
#include <poll.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include "terminalSync.h"

namespace {
	thread_local unsigned long sessions = 0;
	thread_local bool workerResizePending = false;

	/**
	 * @brief Signal the terminal driver that the next editor event is ready.
	 */
	void announce(const char* marker) noexcept {
		const int saved = errno;
		if (::isatty(STDIN_FILENO) && ::isatty(STDOUT_FILENO) && ::isatty(STDERR_FILENO)) {
			std::fflush(stdout);
			std::fputs(marker, stderr);
			std::fflush(stderr);
		}
		errno = saved;
	}
} // namespace

/**
 * @brief Return the number of editor sessions observed by this test thread.
 */
unsigned long isocmd_tests::terminal_sync::lineEditorSession() noexcept {
	return sessions;
}

/**
 * @brief Increment the editor session count and emit the input synchronization marker.
 */
void isocmd_tests::terminal_sync::lineEditorStarted() noexcept {
	++sessions;
	announce(input);
}

/**
 * @brief Schedule a resize from a worker during the next pause.
 */
void isocmd_tests::terminal_sync::deliverWorkerResizeOnNextPause() noexcept {
	workerResizePending = true;
}

extern "C" {
	/**
	 * @brief Call the unwrapped ppoll implementation from the test shim.
	 */
	int __real_ppoll(::pollfd*, ::nfds_t, const ::timespec*, const ::sigset_t*);

	/**
	 * The pause implementation enters this ppoll wait after drawing the prompt
	 * and activating terminal and signal guards.
	 * A resize wakes the wait and repaints before the next call.
	 */
	/**
	 * @brief Intercept ppoll to apply the fixture’s scripted behavior.
	 */
	int __wrap_ppoll(::pollfd* fds, ::nfds_t count, const ::timespec* timeout,
		const ::sigset_t* mask) {
		if ((count == 1 || count == 2) && fds && fds[0].fd == STDIN_FILENO && mask) {
			announce(isocmd_tests::terminal_sync::pause);
			if (std::exchange(workerResizePending, false)) {
				// Deliver SIGWINCH on another thread immediately before the real wait.
				// The UI must wake even though no signal interrupts its ppoll().
				std::thread([] {
					::sigset_t unblocked{};
					if (::sigprocmask(SIG_SETMASK, nullptr, &unblocked) != 0 ||
						::sigdelset(&unblocked, SIGWINCH) != 0 ||
						::sigprocmask(SIG_SETMASK, &unblocked, nullptr) != 0 ||
						std::raise(SIGWINCH) != 0) {
						std::terminate();
					}
				}).join();
			}
		}
		return __real_ppoll(fds, count, timeout, mask);
	}
}
