// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cpMvRmBatch.cppm
 * @brief Processes interactive user input into copy, move and delete batches,
 *        coordinating execution, progress and result collection.
 */

export module isocmd.tui.proc.cpMvRmBatch;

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
