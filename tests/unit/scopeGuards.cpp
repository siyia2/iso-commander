// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file scopeGuards.cpp
 * @brief Checks scope cleanup, nested atomic guards and selection-state restoration.
 */

#include "../common/testHarness.h"

import isocmd.backend.infra.refreshState;
import isocmd.frontend.tui.nav.menu;
import isocmd.frontend.common.editor.lineEditor;
import isocmd.frontend.tui.selection.pending;
import isocmd.backend.infra.scopeGuards;
import isocmd.frontend.tui.selection.guards;
import isocmd.frontend.common.editor.bindings.hotkeys;
import isocmd.frontend.common.editor.bindings.completion;
import isocmd.frontend.tui.input.editorGuards;

namespace isocmd_tests {
	namespace {
		struct Unwind {};

		/**
		 * @brief Exercise temporary atomic flag changes through the specified exit path.
		 */
		void changeFlag(std::atomic<bool>& flag, bool early, bool fail) {
			AtomicFlagGuard guard(flag);
			CHECK(flag.load());
			if (fail) {
				throw Unwind{};
			}
			if (early) {
				return;
			}
			CHECK(flag.load());
		}

		/**
		 * @brief Exercise selection guard cleanup on the chosen exit path.
		 */
		void leaveSelection(RefreshState& state, bool unmount, bool early, bool fail) {
			using namespace RetainAndRestoreLineEditorBuffer;
			const std::vector<std::string> paths{"/first.iso"};
			bool nowUnmounting = false;
			IsoListStateGuard listGuard(state.refresh.isAtISOList, state.refresh.filteringIndicator, [&] { return nowUnmounting; });
			select_shared::pending::IsoPendingScope pending(state.list.isoPending, &paths);
			PendingLineEditorTextClearGuard textGuard;
			EditorCompletionModeGuard completeGuard;
			CHECK(state.list.isoPending.source == &paths && state.list.isoPending.paths.empty());
			state.list.isoPending.paths = paths;
			state.refresh.filteringIndicator = true;
			state.refresh.isAtISOList = false;
			g_editorPendingText = "stashed input";
			g_editorCompletionMode = 1;
			nowUnmounting = unmount; // destructor must check the current state
			if (fail) {
				throw Unwind{};
			}
			if (early) {
				return;
			}
			CHECK(state.list.isoPending.paths == paths);
		}
	} // namespace

	/**
	 * @brief Checks restoration on normal exit, early return, exceptions, nesting and release.
	 */
	void atomicScopeGuards() {
		std::atomic<bool> flag{false};
		changeFlag(flag, false, false); CHECK(!flag.load());
		changeFlag(flag, true, false); CHECK(!flag.load());
		try {
			changeFlag(flag, false, true);
			CHECK(false);
		} catch (const Unwind&) {
			CHECK(!flag.load());
		}
		{
			AtomicFlagGuard outer(flag);
			CHECK(flag.load());
			{
				AtomicFlagGuard inner(flag, false);
				CHECK(!flag.load());
			}
			CHECK(flag.load());
			{
				AtomicFlagGuard inner(flag, false);
				inner.release();
			}
			CHECK(!flag.load());
		}
		CHECK(!flag.load());
		{
			AtomicFlagGuard keep(flag);
			keep.release();
		}
		CHECK(flag.load());
		{
			AtomicFlagGuard clear(flag, false);
			CHECK(!flag.load());
		}
		CHECK(flag.load());
	}

	/**
	 * @brief Checks selection-state cleanup on each exit path and unmount-sensitive list restoration.
	 */
	void selectionScopeGuards() {
		RefreshState state;
		// Independently owned sessions cannot overwrite each other's staged paths
		// or pending refresh requests. A suppressed request remains queued.
		{
			auto first = std::make_shared<RefreshState>();
			auto second = std::make_shared<RefreshState>();
			const std::vector<std::string> paths{"/first.iso", "/second.iso"};
			select_shared::pending::IsoPendingScope pending(first->list.isoPending, &paths);
			first->list.isoPending.paths = {paths[1]};
			CHECK(syncIsoPendingDisplay(first->list, false));
			CHECK(first->list.hasPendingSelection && first->list.pendingIndices == std::vector<std::string>{"2"});
			CHECK(!syncIsoPendingDisplay(second->list, false));
			CHECK(second->list.isoPending.paths.empty() && !second->list.hasPendingSelection);
			const auto original = editorEventHook;
			{
				RefreshHookScope outer(first);
				first->refresh.pendingRefreshKind = PendingRefreshKind::MainMenu;
				first->refresh.isAtMain = false;
				{
					AtomicFlagGuard suppressed(first->refresh.suppressPendingRefresh);
					CHECK(editorEventHook() == 0);
					CHECK(first->refresh.pendingRefreshKind == PendingRefreshKind::MainMenu);
					{
						RefreshHookScope inner(second);
						second->refresh.pendingRefreshKind = PendingRefreshKind::IsoList;
						CHECK(editorEventHook() == 0);
						CHECK(second->refresh.pendingRefreshKind == PendingRefreshKind::None);
					}
					CHECK(editorEventHook() == 0);
					CHECK(first->refresh.pendingRefreshKind == PendingRefreshKind::MainMenu);
				}
				CHECK(editorEventHook() == 0);
				CHECK(first->refresh.pendingRefreshKind == PendingRefreshKind::None);
			}
			CHECK(editorEventHook == original);
		}

		using namespace RetainAndRestoreLineEditorBuffer;
		for (bool unmount : {false, true}) {
			for (int exit = 0; exit < 3; ++exit) {
				state.refresh.isAtISOList = true;
				state.refresh.filteringIndicator = false;
				g_editorCompletionMode = 0;
				state.list.isoPending.paths = {"stale.iso"};
				try {
					leaveSelection(state, unmount, exit == 1, exit == 2);
					CHECK(exit != 2);
				} catch (const Unwind&) {
					CHECK(exit == 2);
				}
				CHECK(state.refresh.isAtISOList.load() == !unmount);
				CHECK(!state.refresh.filteringIndicator.load());
				CHECK(state.list.isoPending.source == nullptr && state.list.isoPending.paths.empty());
				CHECK(g_editorPendingText.empty() && g_editorCompletionMode == 0);
			}
		}
		// A list which was already inactive must remain inactive.
		state.refresh.isAtISOList = false;
		{ IsoListStateGuard guard(state.refresh.isAtISOList, state.refresh.filteringIndicator, [] { return false; }); state.refresh.isAtISOList = true; }
		CHECK(!state.refresh.isAtISOList.load());
	}
} // namespace isocmd_tests
