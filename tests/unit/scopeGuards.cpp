// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file scopeGuards.cpp
 * @brief Checks scope cleanup, nested atomic guards and selection-state restoration.
 */

#include "../common/testHarness.h"

import isocmd.infra.refreshState;
import isocmd.app.main;
import isocmd.input.lineEditor.lineEditor;
import isocmd.selection.pendingSelection;
import isocmd.util.scopeGuards;
import isocmd.selection.selectionGuards;
import isocmd.input.lineEditor.editorKeybindings;
import isocmd.input.lineEditor.promptCompletion;
import isocmd.input.lineEditor.editorGuards;

namespace isocmd_tests {

	namespace {
		enum class Exit { Normal, Early, Failure };

		/**
		 * @brief Exercise temporary atomic flag changes through the specified exit path.
		 */
		bool changeFlag(std::atomic<bool>& flag, Exit path) {

			AtomicFlagGuard guard(flag);
			CHECK(flag.load());
			if (path == Exit::Failure) return false;
			if (path == Exit::Early) return true;
			CHECK(flag.load());
			return true;

		}

		/**
		 * @brief Exercise selection guard cleanup on the chosen exit path.
		 */
		bool leaveSelection(RefreshState& state, bool unmount, Exit path) {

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
			if (path == Exit::Failure) return false;
			if (path == Exit::Early) return true;
			CHECK(state.list.isoPending.paths == paths);
			return true;

		}
	}

	/**
	 * @brief Checks restoration on normal exit, early return, failure, nesting and release.
	 */
	void atomicScopeGuards() {

		std::atomic<bool> flag{false};
		for (auto path : {Exit::Normal, Exit::Early, Exit::Failure}) {
			CHECK(changeFlag(flag, path) == (path != Exit::Failure));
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
			for (auto path : {Exit::Normal, Exit::Early, Exit::Failure}) {
				state.refresh.isAtISOList = true;
				state.refresh.filteringIndicator = false;
				g_editorCompletionMode = 0;
				state.list.isoPending.paths = {"stale.iso"};
				CHECK(leaveSelection(state, unmount, path) == (path != Exit::Failure));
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
}
