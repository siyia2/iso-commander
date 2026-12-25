// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file monitor.cpp
 * @brief Linux kernel device and mount notification handling.
 */

module;
#include <linux/netlink.h>

module isocmd.write2usb.device.monitor;

import std;
import isocmd.platform.posix;

namespace WriteDeviceMonitor {
	int Monitor::subscribe() {
		const int fd = posix::socket(posix::kAF_NETLINK, posix::kSOCK_DGRAM | posix::kSOCK_NONBLOCK | posix::kSOCK_CLOEXEC,
			NETLINK_KOBJECT_UEVENT);
		if (fd < 0) {
			return -1;
		}
		sockaddr_nl addr{};
		addr.nl_family = posix::kAF_NETLINK;
		addr.nl_groups = 1;
		if (posix::bind(fd, reinterpret_cast<posix::sockaddr*>(&addr), sizeof(addr)) < 0) {
			posix::close(fd);
			return -1;
		}
		return fd;
	}

	Monitor::Monitor(bool enabled) {
		if (enabled) {
			deviceFd = subscribe();
			mountFd = posix::open("/proc/self/mounts", posix::kO_RDONLY | posix::kO_CLOEXEC);
		}
	}

	Monitor::~Monitor() {
		if (deviceFd >= 0) {
			posix::close(deviceFd);
		}
		if (mountFd >= 0) {
			posix::close(mountFd);
		}
	}

	bool Monitor::active() const { return deviceFd >= 0; }

	bool Monitor::blockEvent(const char* data, std::size_t size) {
		while (size != 0) {
			const auto* end = static_cast<const char*>(std::memchr(data, '\0', size));
			if (!end) {
				return false;
			}
			const auto length = static_cast<std::size_t>(end - data);
			if (length == sizeof("SUBSYSTEM=block") - 1 &&
				std::memcmp(data, "SUBSYSTEM=block", length) == 0) {
				return true;
			}
			data = end + 1;
			size -= length + 1;
		}
		return false;
	}

	bool Monitor::devicesChanged() {
		if (!active()) {
			return false;
		}
		bool changed = false;
		for (int i = 0; i < 64; ++i) {
			char buffer[8192];
			sockaddr_nl sender{};
			posix::socklen_t length = sizeof(sender);
			const auto n = posix::recvfrom(deviceFd, buffer, sizeof(buffer), posix::kMSG_TRUNC,
				reinterpret_cast<posix::sockaddr*>(&sender), &length);
			if (n < 0) {
				if (posix::error() == posix::kEAGAIN || posix::error() == posix::kEWOULDBLOCK) {
					return changed;
				}
				if (posix::error() == posix::kEINTR || posix::error() == posix::kENOBUFS) {
					return true;
				}
				posix::close(deviceFd);
				deviceFd = -1;
				return true;
			}
			if (sender.nl_pid == 0 && length == sizeof(sender)) {
				changed |= n > static_cast<posix::ssize_t>(sizeof(buffer)) ||
					blockEvent(buffer, static_cast<std::size_t>(n));
			}
		}
		return changed;
	}

	Monitor::Changes Monitor::changes() {
		posix::pollfd descriptors[] = {{deviceFd, posix::kPOLLIN, 0}, {mountFd, posix::kPOLLPRI, 0}};
		if (deviceFd < 0 && mountFd < 0) {
			return {};
		}
		if (posix::poll(descriptors, 2, 0) < 0) {
			return {active(), mountFd >= 0};
		}
		Changes result;
		if (descriptors[0].revents & (posix::kPOLLHUP | posix::kPOLLNVAL)) {
			posix::close(deviceFd);
			deviceFd = -1;
			result.devices = true;
		} else if (descriptors[0].revents & (posix::kPOLLIN | posix::kPOLLERR)) {
			result.devices = devicesChanged();
		}
		if (descriptors[1].revents & (posix::kPOLLHUP | posix::kPOLLNVAL)) {
			posix::close(mountFd);
			mountFd = -1;
			result.mounts = true;
		} else {
			result.mounts = (descriptors[1].revents & (posix::kPOLLPRI | posix::kPOLLERR)) != 0;
		}
		return result;
	}
} // namespace WriteDeviceMonitor
