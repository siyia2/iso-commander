// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file workflow.cpp
 * @brief Interactive USB write workflow.
 */

module isocmd.frontend.tui.write2usb.workflow;

import std;
import isocmd.frontend.tui.ops.shared.elevation;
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

/** @brief Keep the screen alive through the confirmation pause so the final report can repaint on resize. */
void writeToUsb(const std::string& input, const std::vector<std::string>& isoFiles) {
	clearScrollBuffer();
	std::unordered_set<int> indicesToProcess;

	setupSignalHandlerCancellations();
	GlobalState::g_operationCancelled.store(false);

	tokenizeInput(input, isoFiles.size(), indicesToProcess);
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

	if (posix::geteuid() != 0) {
		elevation::Paths paths;
		paths.reserve(selectedIsos.size());
		for (auto& iso : selectedIsos) {
			paths.push_back(std::move(iso.path));
		}
		elevation::launch("write2usb", paths);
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
