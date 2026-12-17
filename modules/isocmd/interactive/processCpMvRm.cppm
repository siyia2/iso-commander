// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file processCpMvRm.cppm
 * @brief Interactive copy, move and removal batch processing.
 */

export module isocmd.interactive.processCpMvRm;

import std;

export {

	/**
	 * @brief Processes a user selection for Copy, Move, or Remove.
	 */
	void processInputForCpMvRm(
		const std::string &input,
		const std::vector<std::string> &isoFiles,
		const std::string &process,
		bool &resetFilterAfterOperation,
		bool &filterHistory,
		bool &verbose
	);

}
