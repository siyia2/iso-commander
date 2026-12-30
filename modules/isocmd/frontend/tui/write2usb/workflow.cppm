// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file workflow.cppm
 * @brief Interactive USB write workflow.
 */

export module isocmd.frontend.tui.write2usb.workflow;

import std;

export {
	/**
	 * @brief Entry point for the write-to-USB workflow.
	 */
	void writeToUsb(const std::string& input, const std::vector<std::string>& isoFiles);
}
