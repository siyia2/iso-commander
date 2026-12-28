// SPDX-License-Identifier: GPL-3.0-or-later

/** @file state.cppm
 * @brief Editor-owned selection and pagination state.
 */
export module isocmd.backend.selection.state;

import std;

export {
	/**
	 * @brief Path-based staging; only accessed by the editor thread.
	 */
	struct PendingIsoSelection {
		std::vector<std::string> paths;
		const std::vector<std::string>* source = nullptr;
		std::vector<std::string> displayTokens;
		std::uint64_t generation = 0, displayGeneration = 0, displaySourceRevision = 0;
		const std::vector<std::string>* displaySource = nullptr;

		/** @brief Invalidate after changing staged paths or a session-owned source. */
		void invalidateDisplay() { ++generation; }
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
}
