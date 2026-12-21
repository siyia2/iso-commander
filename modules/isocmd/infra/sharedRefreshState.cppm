// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file sharedRefreshState.cppm
 * @brief Shared state for background refresh and interactive repaint coordination.
 */

export module isocmd.infra.sharedRefreshState;

import std;

export {

	/**
	 * @brief Only the editor thread consumes refresh requests and renders the terminal.
	 */
	enum class PendingRefreshKind { None, MainMenu, IsoList };

	/**
	 * @brief Path-based staging; only accessed by the editor thread.
	 */
	struct PendingIsoSelection {
		std::vector<std::string> paths;
		const std::vector<std::string>* source = nullptr;
	};

	/** @brief Atomic refresh publication and interactive screen coordination. */
	struct RefreshCoordination {
		std::atomic<PendingRefreshKind> pendingRefreshKind{PendingRefreshKind::None};
		std::atomic<bool> suppressPendingRefresh{false};
		std::atomic<bool> filteringIndicator{false};
		std::atomic<bool> isAtMain{true};
		std::atomic<bool> isAtISOList{false};
	};

	/** @brief Common editor-thread-owned selection and pagination state. */
	struct SelectionViewState {
		std::vector<std::string> pendingIndices;
		PendingIsoSelection isoPending;
		bool isFiltered = false;
		bool hasPendingSelection = false;
		std::size_t currentPage = 0;
		std::size_t originalPage = 0;
	};

	/** @brief ISO-specific editor-thread-owned view state. */
	struct IsoListViewState : SelectionViewState {
		std::vector<std::string> filteredFiles;
		bool resetFilterAfterOperation = false;
		std::string listSubtype;
	};

	/** @brief Background worker lifecycle and synchronization with the editor. */
	struct WorkerCoordination {
		std::mutex importMutex;
		std::condition_variable importCV;
		std::atomic<bool> isImportRunning{false};
		std::atomic<bool> isWatcherRunning{false};
		std::atomic<bool> stopImport{false};
		// Serializes import completion publication with list rendering.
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
