// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file sharedRefreshState.cppm
 * @brief Shared state for background refresh and interactive repaint coordination.
 */

export module isocmd.core.sharedRefreshState;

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

	struct RefreshState {
		// Interactive-session state; workers retain this object while publishing.
		std::atomic<PendingRefreshKind> pendingRefreshKind{PendingRefreshKind::None};
		std::atomic<bool> suppressPendingRefresh{false};
		std::atomic<bool> filteringIndicator{false};
		std::atomic<bool> isAtMain{true};
		std::atomic<bool> isAtISOList{false};

		std::vector<std::string> filteredFiles;
		std::vector<std::string> pendingIndices;
		PendingIsoSelection isoPending;
		bool isFiltered = false;
		bool hasPendingSelection = false;
		bool resetFilterAfterOperation = false;
		std::string listSubtype;
		std::size_t currentPage = 0;
		std::size_t originalPage = 0;
		std::mutex importMutex;
		std::condition_variable importCV;
		std::atomic<bool> isImportRunning{false};
		std::atomic<bool> isWatcherRunning{false};
		std::atomic<bool> stopImport{false};
		std::mutex printMutex;
		std::condition_variable workerCV;
		std::mutex workerMutex;
		std::atomic<std::size_t> activeWorkers{0};
	};

}
