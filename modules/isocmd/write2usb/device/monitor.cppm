
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file monitor.cppm
 * @brief Kernel device and mount notification monitor.
 *
 * Provides nonblocking notifications for USB-backed block-device changes
 * and mount-table updates. Periodic reconciliation handles missed events
 * and unavailable notification sources.
 */

export module isocmd.write2usb.device.monitor;

import std;

export namespace WriteDeviceMonitor {
	/**
	 * @brief Monitor USB block-device and mount changes.
	 *
	 * Owns kernel notification descriptors for one mapping prompt.
	 * Device events are filtered by block subsystem, action and USB ancestry.
	 */
	class Monitor {
		int deviceFd = -1;
		int mountFd = -1;

		/**
		 * @brief Subscribe to Linux kernel device uevents.
		 * @return Netlink socket descriptor, or -1 on failure.
		 */
		static int subscribe();

		/**
		 * @brief Drain a bounded batch of pending device notifications.
		 * @return true when changes require reconciliation.
		 *
		 * Request a rescan on notification loss. Permanent socket failures also
		 * disable device monitoring so the prompt resumes 300 ms discovery.
		 */
		bool devicesChanged();

	public:
		/**
		 * @brief Notification readiness snapshot.
		 *
		 * Indicates whether device or mount changes require refreshing.
		 */
		struct Changes {
			bool devices = false;
			bool mounts = false;
		};

		/**
		 * @brief Initialize notification monitoring.
		 * @param enabled Whether notification sources should be opened.
		 */
		explicit Monitor(bool enabled);

		/** @brief Disable copying of notification descriptor ownership. */
		Monitor(const Monitor&) = delete;

		/** @brief Disable copy assignment of notification descriptor ownership. */
		Monitor& operator=(const Monitor&) = delete;

		/** @brief Release owned notification descriptors. */
		~Monitor();

		/**
		 * @brief Check whether kernel device notifications are available.
		 * @return true if the device notification socket is active.
		 */
		bool active() const;

		/**
		 * @brief Recognize relevant USB block-device notifications.
		 * @param data Null-separated kernel uevent properties.
		 * @param size Size of the notification in bytes.
		 * @return true for a matching action, block subsystem and USB bus path.
		 */
		static bool blockEvent(const char* data, std::size_t size);

		/**
		 * @brief Check both notification sources using nonblocking polling.
		 * @return Device and mount change indicators.
		 */
		Changes changes();
	};
} // namespace WriteDeviceMonitor
