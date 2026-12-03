// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.select.select;

import std;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

// Forward declarations
struct RefreshState;

/// Opens the interactive image selection screen for conversion.
void selectForImageFiles(const std::string& fileType, std::vector<std::string>& files,
                         bool& list, std::shared_ptr<RefreshState> state);

// --- Data Loading & List Display ---

/// While an ISO select screen is active, projects its staged selection (held as
/// paths) onto pendingIndices as source indices, merged into ranges, against the
/// list as it is right now. Returns false when no select screen is active, so
/// the caller manages its own pending state. Called by the ISO / mounted-ISO
/// loaders right before they print.
bool syncIsoPendingDisplay(RefreshState* state, std::vector<std::string>& pendingIndices,
                           bool& hasPendingProcess,
                           bool importRunning);

/// Loads and displays the ISO list from the database / cache.
bool loadAndDisplayIso(
    std::vector<std::string> &filteredFiles,
    bool &isFiltered,
    const std::string &listSubType,
    bool &umountMvRmBreak,
    std::vector<std::string> &pendingIndices,
    bool &hasPendingProcess,
    std::size_t &currentPage,
    std::size_t &originalPage,
    std::shared_ptr<RefreshState> state
);

/// Loads and displays currently mounted ISOs.
bool loadAndDisplayMountedISOs(
    std::vector<std::string> &isoDirs,
    std::vector<std::string> &filteredFiles,
    bool &isFiltered,
    bool &umountMvRmBreak,
    std::vector<std::string> &pendingIndices,
    bool &hasPendingProcess,
    std::size_t &currentPage,
    std::size_t &originalPage,
    std::shared_ptr<RefreshState> state
);

/// Loads and displays non-ISO image files (MDF, NRG, DAA/GBI, UIF, B5I/BWI, CDI, PDI, BIN/IMG)
/// for conversion.
void loadAndDisplayImageFiles(
    std::vector<std::string> &files,
    const std::string &fileType,
    bool &need2Sort,
    bool &isFiltered,
    bool &list,
    std::vector<std::string> &pendingIndices,
    bool &hasPendingProcess,
    std::size_t &currentPage,
    std::shared_ptr<RefreshState> state
);

// --- Input Processing & Action Handlers ---

/// Processes a user selection for Mount or Unmount.
void processInputForMountOrUmount(
    const std::string &input,
    const std::vector<std::string> &files,
    bool &umountMvRmBreak,
    bool &verbose,
    bool isUnmount
);

/// Processes a user selection for Copy, Move, or Remove.
void processInputForCpMvRm(
    const std::string &input,
    const std::vector<std::string> &isoFiles,
    const std::string &process,
    bool &umountMvRmBreak,
    bool &filterHistory,
    bool &verbose
);

/// Processes a user selection for converting images to ISO.
void processInputForConversions(
    const std::string &input,
    std::vector<std::string> &fileList,
    const bool &modeMdf,
    const bool &modeNrg,
    const bool &modeDaa,
    bool &verbose,
    const bool &modeUif = false,
    const bool &modeB5i = false,
    const bool &modeCdi = false,
    const bool &modePdi = false
);

/// Handles the write-to-USB flow for a user selection.
void writeToUsb(
    const std::string &input,
    const std::vector<std::string> &isoFiles
);

// --- Pagination ---

/// Handles pagination keys, help ('?'), and display toggles ('*', '~').
bool processPaginationHelpAndDisplay(
    const std::string& inputString,
    std::size_t& totalPages,
    std::size_t& currentPage,
    bool& isFiltered,
    bool& needsClrScrn,
    const std::string& operation,
    bool& need2Sort,
    std::atomic<bool>* isAtISOList,
    std::vector<std::string>& filteredFiles,
    std::atomic<bool>* filteringIndicator = nullptr
);

// --- Utility & Cleanup ---

/// Displays the results of a selection session.
void handleSelectIsoFilesResults(
    const std::string &operation,
    bool &verbose,
    bool &isFiltered,
    bool &umountMvRmBreak
);

} // extern "C++"
