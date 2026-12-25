// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file guards.cpp
 * @brief RAII guards for selection keybindings and ISO list state.
 */

module isocmd.frontend.tui.selection.guards;

import std;
import isocmd.frontend.common.editor.bindings.hotkeys;
import isocmd.frontend.common.editor.bindings.completion;

/**
 * @brief Installs the custom line-editor keybindings used during selection.
 */
LineEditorKeybindingGuard::LineEditorKeybindingGuard() {
	setup_custom_keybindingsForSelect();
}

/**
 * @brief Resets selection keybindings and clears retained pending editor text.
 */
LineEditorKeybindingGuard::~LineEditorKeybindingGuard() {
	reset_custom_keybindingsForSelect();
	RetainAndRestoreLineEditorBuffer::g_editorPendingText.clear();
}

/**
 * @brief Reinstalls the custom selection keybindings after a temporary reset.
 */
void LineEditorKeybindingGuard::restore() {
	setup_custom_keybindingsForSelect();
}

/**
 * @brief Restores the previous ISO-list state unless the unmount check succeeds.
 *
 * Always clears the session filtering indicator when leaving the guarded scope.
 */
IsoListStateGuard::~IsoListStateGuard() {
	if (!isUnmountCheck_()) {
		isAtISOList_.store(wasAtList_, std::memory_order_release);
	}

	filteringIndicator_.store(false, std::memory_order_release);
}
