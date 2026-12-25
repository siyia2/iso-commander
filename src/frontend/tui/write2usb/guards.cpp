// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file guards.cpp
 * @brief Implementation of USB prompt editor guards.
 */

module isocmd.frontend.tui.write2usb.guards;

import std;
import isocmd.backend.platform.posix;
import isocmd.frontend.common.editor.lineEditor;
import isocmd.frontend.common.editor.bindings.confirmation;
import isocmd.frontend.common.terminal.control;
import isocmd.frontend.common.editor.bindings.completion;

namespace {
	/**
	 * @brief Installs mapping-prompt completion and history keybindings.
	 * Suppresses completion listings, enables Tab completion and Ctrl+L clearing,
	 * and maps arrow and page keys to history navigation.
	 */
	void applyMappingPromptBindings() {
		editorCompletionDisplayHook = [](const std::vector<std::string>&, int, int) {};

		editorCompletionHook = completeUsbMapping;
		editorBindKey('\t', completeMappingPrompt);
		editorBindKey('\f', clearScreenAndBuffer);
		editorBindKeySequence("\033[A", editorPreviousHistory);
		editorBindKeySequence("\033[B", editorNextHistory);
		editorBindKeySequence("\033[5~", editorPreviousHistory);
		editorBindKeySequence("\033[6~", editorNextHistory);
	}
} // namespace

/**
 * @brief Establishes the mapping-prompt configuration and terminal input policy.
 */
TerminalStateGuard::TerminalStateGuard() {
	applyMappingPromptBindings();

	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();
	clearScrollBuffer();
}

/**
 * @brief Resets editor hooks and bindings; signal and VEOF settings are not restored.
 */
TerminalStateGuard::~TerminalStateGuard() {
	restoreLineEditor();
}

/**
 * @brief Disables completion, clearing and history keys for confirmation.
 */
ConfirmationModeGuard::ConfirmationModeGuard() {
	disableLineEditorForConfirmation();
}

/**
 * @brief Reinstates the mapping-prompt configuration on scope exit.
 */
ConfirmationModeGuard::~ConfirmationModeGuard() {
	setupLineEditor();
}

/**
 * @brief Uses the same binding configuration as TerminalStateGuard.
 */
void ConfirmationModeGuard::setupLineEditor() {
	applyMappingPromptBindings();
}
