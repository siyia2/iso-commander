// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file refreshState.cppm
 * @brief Shared state for background refresh and interactive repaint coordination.
 */

export module isocmd.backend.infra.refreshState;

import std;
import isocmd.backend.selection.state;

export {
	/**
	 * @brief Only the editor thread consumes refresh requests and renders the terminal.
	 */
	enum class PendingRefreshKind { None, MainMenu, IsoList };

	/** @brief Atomic refresh publication and interactive screen coordination. */
	struct RefreshCoordination {
		std::atomic<PendingRefreshKind> pendingRefreshKind{PendingRefreshKind::None};
		std::atomic<bool> suppressPendingRefresh{false};
		std::atomic<bool> filteringIndicator{false};
		std::atomic<bool> isAtMain{true};
		std::atomic<bool> isAtISOList{false};
	};

	/** @brief Background worker lifecycle and synchronization with the editor. */
	struct WorkerCoordination {
		/**
		 * Hold when publishing completion or a stop that satisfies importCV waiters.
		 */
		std::mutex importMutex;
		std::condition_variable importCV;
		std::atomic<bool> isImportRunning{false};
		std::atomic<bool> isWatcherRunning{false};
		std::atomic<bool> stopImport{false};
		/**
		 * Serializes list output only; import completion never takes this lock.
		 */
		std::mutex printMutex;
		std::atomic<std::size_t> activeWorkers{0};
	};

	/** @brief Shared session lifetime retained by background workers. */
	struct RefreshState {
		RefreshCoordination refresh;
		IsoListViewState list;
		WorkerCoordination workers;
	};
}
