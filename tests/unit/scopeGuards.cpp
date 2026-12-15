// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file scopeGuards.cpp
 * @brief Checks scope cleanup, nested atomic guards and selection-state restoration.
 */

#include "../common/testHarness.h"

import isocmd.core.sharedRefreshState;
import isocmd.app.main;
import isocmd.input.lineEditor.lineEditor;
import isocmd.select.pendingSelection;
import isocmd.util.scopeGuards;
import isocmd.select.selectShared;
import isocmd.input.lineEditor.promptCompletion;
import isocmd.ops.cpMvRm.cpMvRm;
import isocmd.input.lineEditor.editorGuards;

namespace isocmd_tests {

	namespace {
		struct Unwind {};

		/**
		 * @brief Exercise temporary atomic flag changes through the specified exit path.
		 */
		void changeFlag(std::atomic<bool>& flag, bool early, bool fail) {

			AtomicFlagGuard guard(flag);
			CHECK(flag.load());
			if (fail) throw Unwind{};
			if (early) return;
			CHECK(flag.load());

		}

		/**
		 * @brief Exercise selection guard cleanup on the chosen exit path.
		 */
		void leaveSelection(RefreshState& state, bool unmount, bool early, bool fail) {

			using namespace RetainAndRestoreLineEditorBuffer;
			const std::vector<std::string> paths{"/first.iso"};
			bool nowUnmounting = false;
			IsoListStateGuard listGuard(state.isAtISOList, state.filteringIndicator, [&] { return nowUnmounting; });
			select_shared::pending::IsoPendingScope pending(state.isoPending, &paths);
			PendingLineEditorTextClearGuard textGuard;
			EditorCompletionModeGuard completeGuard;
			CHECK(state.isoPending.source == &paths && state.isoPending.paths.empty());
			state.isoPending.paths = paths;
			state.filteringIndicator = true;
			state.isAtISOList = false;
			g_editorPendingText = "stashed input";
			g_editorCompletionMode = 1;
			nowUnmounting = unmount; // destructor must check the current state
			if (fail) throw Unwind{};
			if (early) return;
			CHECK(state.isoPending.paths == paths);

		}
	}

	/**
	 * @brief Checks restoration on normal exit, early return, exceptions, nesting and release.
	 */
	void atomicScopeGuards() {

		std::atomic<bool> flag{false};
		changeFlag(flag, false, false); CHECK(!flag.load());
		changeFlag(flag, true, false); CHECK(!flag.load());
		try { changeFlag(flag, false, true); CHECK(false); }
		catch (const Unwind&) { CHECK(!flag.load()); }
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
			select_shared::pending::IsoPendingScope pending(first->isoPending, &paths);
			first->isoPending.paths = {paths[1]};
			CHECK(syncIsoPendingDisplay(first.get(), first->pendingIndices, first->hasPendingSelection, false));
			CHECK(first->hasPendingSelection && first->pendingIndices == std::vector<std::string>{"2"});
			CHECK(!syncIsoPendingDisplay(second.get(), second->pendingIndices, second->hasPendingSelection, false));
			CHECK(second->isoPending.paths.empty() && !second->hasPendingSelection);
			const auto original = editorEventHook;
			{
				RefreshHookScope outer(first);
				first->pendingRefreshKind = PendingRefreshKind::MainMenu;
				first->isAtMain = false;
				{
					AtomicFlagGuard suppressed(first->suppressPendingRefresh);
					CHECK(editorEventHook() == 0);
					CHECK(first->pendingRefreshKind == PendingRefreshKind::MainMenu);
					{
						RefreshHookScope inner(second);
						second->pendingRefreshKind = PendingRefreshKind::IsoList;
						CHECK(editorEventHook() == 0);
						CHECK(second->pendingRefreshKind == PendingRefreshKind::None);
					}
					CHECK(editorEventHook() == 0);
					CHECK(first->pendingRefreshKind == PendingRefreshKind::MainMenu);
				}
				CHECK(editorEventHook() == 0);
				CHECK(first->pendingRefreshKind == PendingRefreshKind::None);
			}
			CHECK(editorEventHook == original);
		}

		using namespace RetainAndRestoreLineEditorBuffer;
		for (bool unmount : {false, true}) {
			for (int exit = 0; exit < 3; ++exit) {
				state.isAtISOList = true;
				state.filteringIndicator = false;
				g_editorCompletionMode = 0;
				state.isoPending.paths = {"stale.iso"};
				try { leaveSelection(state, unmount, exit == 1, exit == 2); CHECK(exit != 2); }
				catch (const Unwind&) { CHECK(exit == 2); }
				CHECK(state.isAtISOList.load() == !unmount);
				CHECK(!state.filteringIndicator.load());
				CHECK(state.isoPending.source == nullptr && state.isoPending.paths.empty());
				CHECK(g_editorPendingText.empty() && g_editorCompletionMode == 0);
			}
		}
		// A list which was already inactive must remain inactive.
		state.isAtISOList = false;
		{ IsoListStateGuard guard(state.isAtISOList, state.filteringIndicator, [] { return false; }); state.isAtISOList = true; }
		CHECK(!state.isAtISOList.load());

	}
}
