// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mountBatch.cppm
 * @brief Processes interactive user input into mount and unmount batches,
 *        coordinating execution, progress and result collection.
 */

export module isocmd.frontend.tui.proc.mountBatch;

import std;

export {
	/**
	 * @brief Processes a user selection for Mount or Unmount.
	 */
	void processInputForMountOrUmount(
		const std::string &input,
		const std::vector<std::string> &files,
		bool &resetFilterAfterOperation,
		bool &verbose,
		bool isUnmount
	);
}
