// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file monitorIo.h
 * @brief Integration-only calls for the device monitor's simulated notification sources.
 */

#pragma once

#include <cstddef>
#include <poll.h>
#include <sys/socket.h>

namespace isocmd_tests::monitorIo {
	int socket(int, int, int);
	int bind(int, const ::sockaddr*, ::socklen_t);
	int poll(::pollfd*, ::nfds_t, int);
	::ssize_t recvfrom(int, void*, std::size_t, int, ::sockaddr*, ::socklen_t*);
} // namespace isocmd_tests::monitorIo
