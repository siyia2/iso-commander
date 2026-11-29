// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file
 * @brief Emits test-only PTY synchronization markers at editor and pause boundaries.
 */

#include "terminalSync.h"

import std;
import isocmd.platform.posix;

namespace {
	thread_local unsigned long sessions = 0;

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

unsigned long isocmd_tests::terminal_sync::lineEditorSession() noexcept {

	return sessions;

}

void isocmd_tests::terminal_sync::lineEditorStarted() noexcept {

	++sessions;
	announce(input);

}

extern "C" {
int __real_ppoll(posix::pollfd*, posix::nfds_t, const posix::timespec*, const posix::sigset_t*);

// The pause implementation enters this ppoll wait after drawing the prompt
// and activating terminal and signal guards.
// A resize interrupts the wait and repaints before the next call.
int __wrap_ppoll(posix::pollfd* fds, posix::nfds_t count, const posix::timespec* timeout,
                 const posix::sigset_t* mask) {

	if (count == 1 && fds && fds[0].fd == posix::kSTDIN_FILENO && !timeout && mask)
		announce(isocmd_tests::terminal_sync::pause);
	return __real_ppoll(fds, count, timeout, mask);

}
}
