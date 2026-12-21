// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file windowsWriter.cppm
 * @brief Windows installation media creation and partition setup.
 */

export module isocmd.write2usb.windows.windowsWriter;

import std;
import isocmd.platform.joiningThread;
import isocmd.write2usb.state.writeState;

export {
	namespace write2usb_detail {
		/// Stop sampling before verification or when a copy returns early.
		class WindowsCopyMonitor {
			std::atomic<bool> stopping{false};
			posix::JoiningThread worker;

		public:
			~WindowsCopyMonitor() { stop(); }
			bool start(ProgressInfo& slot, const std::atomic<std::uint64_t>& written,
				std::uint64_t totalBytes);
			void stop() {
				stopping.store(true);
				worker.join();
				stopping.store(false);
			}
		};
	}


	// ------------------- Windows ISO writer (windowsWriter.cpp) -------------------

	/**
	 * @brief Writes a Windows-family ISO to a block device by partitioning,
	 *        formatting and copying files.
	 */
	bool writeWindowsIsoToDevice(const std::string& isoPath,
		const std::string& device,
		std::size_t             progressIndex,
		std::vector<ProgressInfo>& progressData);

}
