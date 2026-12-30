// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file workflow.cpp
 * @brief Interactive USB write workflow.
 */

module isocmd.frontend.tui.write2usb.workflow;

import std;
import isocmd.backend.platform.posix;
import isocmd.backend.infra.cancellation;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.tui.input.parsing.tokenize;
import isocmd.backend.config.settings;
import isocmd.frontend.util.prompts.pause;
import isocmd.frontend.util.display.themes;
import isocmd.frontend.util.write2usb.screen;
import isocmd.frontend.tui.write2usb.mapping;
import isocmd.frontend.util.write2usb.dispatch;
import isocmd.backend.write2usb.state.task;

/**
 * @brief Entry point for the write-to-USB workflow.
 *
 * Orchestrates the full flashing process:
 * 1. Parses the raw @p input string into unique ISO indices.
 * 2. Resolves filesystem metadata (size, name) for each selected ISO,
 *    skipping any files that are inaccessible or no longer present.
 * 3. Prompts the user for target device mappings via collectDeviceMappings.
 * 4. Clears staged pending indices and paths upon successful confirmation.
 * 5. Executes the flashing process via performWriteOperation, which returns
 *    the live WriteScreen.
 * 6. Keeps that screen alive while waiting for the user to press Enter, so
 *    the result screen still re-truncates and re-wraps when the terminal is
 *    resized, then stops it.
 *
 * @param input          Raw selection string from the main menu (e.g. "1 3-5").
 * @param isoFiles       Full ordered list of available ISO paths.
 */
void writeToUsb(const std::string& input, const std::vector<std::string>& isoFiles) {
	clearScrollBuffer();
	std::unordered_set<int> indicesToProcess;

	setupSignalHandlerCancellations();
	GlobalState::g_operationCancelled.store(false);

	tokenizeInput(input, isoFiles, indicesToProcess);
	if (indicesToProcess.empty()) {
		return;
	}

	std::vector<IsoInfo> selectedIsos;
	for (int idx : indicesToProcess) {
		const std::string& path = isoFiles[idx - 1];
		std::filesystem::path fsPath(path);
		posix::Stat source{};
		if (posix::lstat(path.c_str(), &source) != 0 || !posix::isRegular(source.st_mode)) {
			continue;
		}
		selectedIsos.emplace_back(makeIsoInfo(path, fsPath, static_cast<std::uintmax_t>(source.st_size)));
	}

	if (selectedIsos.empty()) {
		return;
	}

	auto validPairs = collectDeviceMappings(selectedIsos);
	if (validPairs.empty()) {
		return;
	}

	auto screen = performWriteOperation(validPairs, nullptr, write2usbChecksumEnabled());

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	setWriteScreenPrompt(*screen, std::string(color) + "\n↵ to continue...");

	pressEnterToContinueWithRepaint([&] { repaintWriteScreen(*screen); });

	stopWriteScreen(*screen);
}
