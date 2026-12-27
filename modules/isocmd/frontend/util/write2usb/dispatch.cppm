// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file dispatch.cppm
 * @brief Dispatch of validated USB write requests.
 */

export module isocmd.frontend.util.write2usb.dispatch;

import std;
import isocmd.backend.write2usb.state.task;
import isocmd.frontend.util.write2usb.screen;

export {
	/**
	 * @brief Writes the given (ISO, device) pairs concurrently on the thread pool,
	 * with a live progress display and a final status summary.
	 * If allSucceeded is provided, stores whether every writer succeeded without cancellation.
	 * Setting verify requests readback for every device. On unsupported CPUs,
	 * successfully flushed writes complete with N/A and skip readback.
	 */
	std::shared_ptr<WriteScreen> performWriteOperation(
		const std::vector<std::pair<IsoInfo, std::string>>&, bool* allSucceeded = nullptr, bool verify = false);

	/**
	 * Internal dependency-injected entry points. Production wrappers supply
	 * the real writer and discovery/validation functions.
	 */
	namespace WriteExecution {
		using Writer = bool (*)(const std::string&, const std::string&, std::size_t, std::vector<ProgressInfo>&);

		/**
		 * @brief Run the writer in argument order and wait for every row without displaying progress.
		 */
		bool performSilent(const std::vector<std::pair<IsoInfo, std::string>>&, Writer, bool verify);

		/**
		 * @brief Run the visible USB batch using the supplied writer and verification policy.
		 */
		std::shared_ptr<WriteScreen> performWithWriter(
			const std::vector<std::pair<IsoInfo, std::string>>&, Writer, bool* allSucceeded = nullptr, bool verify = false);
	} // namespace WriteExecution

}
