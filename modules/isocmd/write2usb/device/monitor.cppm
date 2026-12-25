// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file monitor.cppm
 * @brief Kernel device and mount notification monitor.
 */

export module isocmd.write2usb.device.monitor;

import std;

export namespace WriteDeviceMonitor {
	/** @brief Own kernel notification descriptors for one mapping prompt. */
	class Monitor {
		int deviceFd = -1;
		int mountFd = -1;

		/** @brief Subscribe before taking the initial device snapshot. */
		static int subscribe();

		/** @brief Drain a bounded event batch; reconcile on loss or failure. */
		bool devicesChanged();

	public:
		/** @brief Readiness snapshot for both notification descriptors. */
		struct Changes {
			bool devices = false;
			bool mounts = false;
		};

		explicit Monitor(bool enabled);
		Monitor(const Monitor&) = delete;
		Monitor& operator=(const Monitor&) = delete;
		~Monitor();
		bool active() const;

		/** @brief Recognize a complete block subsystem property in a kernel datagram. */
		static bool blockEvent(const char* data, std::size_t size);

		/** @brief Check both notification sources in one nonblocking poll. */
		Changes changes();
	};
} // namespace WriteDeviceMonitor
