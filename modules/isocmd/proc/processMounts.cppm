// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file processMounts.cppm
 * @brief Interactive mount and unmount batch processing.
 */

export module isocmd.proc.processMounts;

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
