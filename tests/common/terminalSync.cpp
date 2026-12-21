// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file terminalSync.cpp
 * @brief Emits test-only PTY synchronization markers at editor and pause boundaries.
 */

#include "terminalSync.h"

import std;
import isocmd.platform.posix;

namespace {
	thread_local unsigned long sessions = 0;
	thread_local bool workerResizePending = false;

	/**
	 * @brief Signal the terminal driver that the next editor event is ready.
	 */
	void announce(const char* marker) noexcept {

		const int saved = posix::error();
		if (posix::isatty(posix::kSTDIN_FILENO) && posix::isatty(posix::kSTDOUT_FILENO) && posix::isatty(posix::kSTDERR_FILENO)) {
			std::fflush(posix::outputStream());
			std::fputs(marker, posix::errorStream());
			std::fflush(posix::errorStream());
		}
		posix::error() = saved;

	}
}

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

// Resolve module types before entering C linkage (GCC 15 lazy loading).
using PollFunction = int(posix::pollfd*, posix::nfds_t, const posix::timespec*, const posix::sigset_t*);
extern "C" PollFunction __real_ppoll;
extern "C" PollFunction __wrap_ppoll;

// The pause implementation enters this ppoll wait after drawing the prompt
// and activating terminal and signal guards.
// A resize wakes the wait and repaints before the next call.
/**
 * @brief Intercept ppoll to apply the fixture’s scripted behavior.
 */
int __wrap_ppoll(posix::pollfd* fds, posix::nfds_t count, const posix::timespec* timeout,
	const posix::sigset_t* mask) {

	if ((count == 1 || count == 2) && fds && fds[0].fd == posix::kSTDIN_FILENO && mask) {
		announce(isocmd_tests::terminal_sync::pause);
		if (std::exchange(workerResizePending, false)) {
			// Deliver SIGWINCH on another thread immediately before the real wait.
			// The UI must wake even though no signal interrupts its ppoll().
			std::thread([] {
				posix::sigset_t unblocked{};
				if (posix::sigprocmask(posix::kSIG_SETMASK, nullptr, &unblocked) != 0 ||
					posix::sigdelset(&unblocked, posix::kSIGWINCH) != 0 ||
					posix::sigprocmask(posix::kSIG_SETMASK, &unblocked, nullptr) != 0 ||
					std::raise(posix::kSIGWINCH) != 0) std::terminate();
			}).join();
		}
	}
	return __real_ppoll(fds, count, timeout, mask);

}
