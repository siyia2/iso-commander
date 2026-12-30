// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file monitor.cpp
 * @brief Linux kernel device and mount notification handling.
 *
 * Monitors USB block-device events through kernel uevents and mount-table
 * changes through /proc/self/mounts. Device notifications are filtered
 * to relevant USB events without additional sysfs access.
 */

module;
#include <linux/netlink.h>
#ifdef ISOCMD_TEST_MONITOR_IO
#include "../../../../tests/common/monitorIo.h"
#endif

module isocmd.frontend.tui.write2usb.monitor;

import std;
import isocmd.backend.platform.posix;

namespace WriteDeviceMonitor {
#ifdef ISOCMD_TEST_MONITOR_IO
	namespace io = isocmd_tests::monitorIo;
#else
	namespace io = posix;
#endif

	/**
	 * @brief Subscribe to Linux kernel device notifications.
	 * @return Netlink socket descriptor on success, or -1 on failure.
	 */
	int Monitor::subscribe() {
		const int fd = io::socket(posix::kAF_NETLINK, posix::kSOCK_DGRAM | posix::kSOCK_NONBLOCK | posix::kSOCK_CLOEXEC,
			NETLINK_KOBJECT_UEVENT);
		if (fd < 0) {
			return -1;
		}
		sockaddr_nl addr{};
		addr.nl_family = posix::kAF_NETLINK;
		addr.nl_groups = 1;
		if (io::bind(fd, reinterpret_cast<posix::sockaddr*>(&addr), sizeof(addr)) < 0) {
			posix::close(fd);
			return -1;
		}
		return fd;
	}

	/**
	 * @brief Initialize device and mount notification monitoring.
	 * @param enabled Whether monitoring should be enabled.
	 *
	 * Failed subscriptions leave the corresponding descriptor inactive,
	 * allowing the caller's periodic refresh mechanism to provide fallback.
	 */
	Monitor::Monitor(bool enabled) {
		if (enabled) {
			deviceFd = subscribe();
			mountFd = posix::open("/proc/self/mounts", posix::kO_RDONLY | posix::kO_CLOEXEC);
		}
	}

	/**
	 * @brief Release all notification descriptors owned by the monitor.
	 */
	Monitor::~Monitor() { closeDescriptors(); }

	/** @brief Disable monitoring and leave cleanup safe to repeat. */
	void Monitor::closeDescriptors() {
		if (deviceFd >= 0) {
			posix::close(deviceFd);
			deviceFd = -1;
		}
		if (mountFd >= 0) {
			posix::close(mountFd);
			mountFd = -1;
		}
	}

	/**
	 * @brief Check whether kernel device notifications are available.
	 * @return true if the device notification socket is active.
	 */
	bool Monitor::active() const { return deviceFd >= 0; }

	/**
	 * @brief Check whether a device path contains a USB bus component.
	 * @param path Kernel device path from a DEVPATH uevent property.
	 * @return true if a numeric USB bus component is present.
	 *
	 * Performs no filesystem access or dynamic allocation.
	 */
	static bool hasUsbBus(std::string_view path) {
		for (auto pos = path.find("/usb"); pos != std::string_view::npos;
			pos = path.find("/usb", pos + 4)) {
			const auto component = path.substr(pos + 4);
			const auto end = component.find('/');
			if (end != 0 && end != std::string_view::npos &&
				component.substr(0, end).find_first_not_of("0123456789") == std::string_view::npos) {
				return true;
			}
		}
		return false;
	}

	/**
	 * @brief Determine whether a kernel notification concerns a USB block device.
	 * @param data Null-separated kernel uevent properties.
	 * @param size Size of the received notification in bytes.
	 * @return true for USB block-device add, remove or change events.
	 *
	 * Every field must be NUL-terminated. Unrelated properties are ignored.
	 * Removability and device eligibility are checked during discovery.
	 */
	bool Monitor::blockEvent(const char* data, std::size_t size) {
		bool block = false;
		bool action = false;
		bool usb = false;
		while (size != 0) {
			const auto* end = static_cast<const char*>(std::memchr(data, '\0', size));
			if (!end) {
				return false;
			}
			const auto length = static_cast<std::size_t>(end - data);
			const std::string_view field(data, length);
			if (field == "SUBSYSTEM=block") {
				block = true;
			} else if (field == "ACTION=add" || field == "ACTION=remove" || field == "ACTION=change") {
				action = true;
			} else if (field.starts_with("DEVPATH=")) {
				usb = hasUsbBus(field.substr(sizeof("DEVPATH=") - 1));
			}
			data = end + 1;
			size -= length + 1;
		}
		return block && action && usb;
	}

	/**
	 * @brief Drain pending kernel device notifications.
	 * @return true if relevant changes occurred or monitoring needs recovery.
	 *
	 * Processes at most 64 notifications per call. Permanently failed sockets
	 * are closed so the caller can fall back to periodic device discovery.
	 */
	bool Monitor::devicesChanged() {
		if (!active()) {
			return false;
		}
		bool changed = false;
		for (int i = 0; i < 64; ++i) {
			char buffer[8192];
			sockaddr_nl sender{};
			posix::socklen_t length = sizeof(sender);
			const auto n = io::recvfrom(deviceFd, buffer, sizeof(buffer), posix::kMSG_TRUNC,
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

	/**
	 * @brief Collect pending device and mount-table notifications.
	 * @return Change flags indicating which resources require refreshing.
	 *
	 * Handle descriptor failures independently. If the combined poll fails,
	 * retain both sources only for a single interrupted tick.
	 */
	Monitor::Changes Monitor::changes() {
		posix::pollfd descriptors[] = {{deviceFd, posix::kPOLLIN, 0}, {mountFd, posix::kPOLLPRI, 0}};
		if (deviceFd < 0 && mountFd < 0) {
			return {};
		}
		if (io::poll(descriptors, 2, 0) < 0) {
			const Changes pending{active(), mountFd >= 0};
			// Allow one interrupted tick. A failed poll cannot identify the faulty source.
			if (posix::error() != posix::kEINTR || pollInterrupted) {
				closeDescriptors();
			}
			pollInterrupted = true;
			return pending;
		}
		pollInterrupted = false;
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
