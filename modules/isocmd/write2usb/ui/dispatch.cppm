// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.write2usb.ui.dispatch;

import std;
import isocmd.write2usb.util.writeState;
import isocmd.write2usb.ui.resizeAndProgress;

export {
/**
 * Writes the given (ISO, device) pairs concurrently on the thread pool,
 * with a live progress display and a final status summary.
 * If allSucceeded is provided, stores whether every writer succeeded without cancellation.
 * verify enables readback before completion for every device in this batch.
 */
std::shared_ptr<WriteScreen> performWriteOperation(
    const std::vector<std::pair<IsoInfo, std::string>>&, bool* allSucceeded = nullptr, bool verify = false);

// Internal dependency-injected entry points. Production wrappers supply
// the real writer and discovery/validation functions.
namespace WriteExecution {
	using Writer = bool (*)(const std::string&, const std::string&, std::size_t, std::vector<ProgressInfo>&);
	std::shared_ptr<WriteScreen> performWithWriter(
	    const std::vector<std::pair<IsoInfo, std::string>>&, Writer, bool* allSucceeded = nullptr, bool verify = false);
}

/** @brief Entry point for the write-to-USB workflow. */
void writeToUsb(const std::string& input, const std::vector<std::string>& isoFiles);

}
