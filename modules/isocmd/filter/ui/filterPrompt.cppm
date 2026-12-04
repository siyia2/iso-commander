// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.filter.ui.filterPrompt;

import std;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

struct RefreshState;

/**
 * @brief Shared mutable filter state, optional operation hooks, and live preview context
 *        for filter entry points.
 * @details Groups caller-owned state pointers and optional callbacks passed into
 *          @c handleFilteringForISO and @c handleFilteringConvert2ISO so call sites
 *          do not repeat long argument lists.
 */
struct FilterEntryContext {
	bool* isFiltered = nullptr;                        /**< Points to caller's flag indicating whether the list is filtered. */
	bool* needsScreenClear = nullptr;                      /**< Points to caller's flag requesting a full screen redraw. */
	bool* filterHistory = nullptr;                     /**< Points to caller's flag indicating filter history should be saved. */
	std::size_t* currentPage = nullptr;                     /**< Points to caller's page index; may be reset after filtering. */
	bool* needsSorting = nullptr;                         /**< Optional pointer to flag requesting resort after filtering. */
	std::vector<std::string>* pendingIndices = nullptr;/**< Optional pointer to caller's pending-selection indices. */
	bool* hasPendingSelection = nullptr;                 /**< Optional pointer to flag indicating a staged process action. */
	std::shared_ptr<RefreshState> state = nullptr;     /**< Optional shared refresh state enabling live main-list preview. */
	std::function<void()> repaintList = nullptr;       /**< Optional callback to repaint normal list on resize when not previewing. */
};

/// Filters the original ISO source (mounted directories or the database list).
/// Returns true only for the filter command ("/"). An existing filtered list
/// is the destination, never the source of a new query.
bool handleFilteringForISO(const std::string& inputString,
                           std::vector<std::string>& filteredFiles,
                           const std::vector<std::string>& isoDirs,
                           bool isUnmount,
                           FilterEntryContext ctx);

/// Filters the original image list, replacing any previous committed filter.
void handleFilteringConvert2ISO(const std::string& inputString,
                                std::vector<std::string>& files,
                                const std::vector<std::string>& sourceFiles,
                                FilterEntryContext ctx);

} // extern "C++"
