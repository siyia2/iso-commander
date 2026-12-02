// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.app.main;

import std;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

struct RefreshState;

/// Binds the native editor's event hook to one interactive refresh session.
/// Construct and destroy on the editor thread, with the session still alive.
class RefreshHookScope {
public:
    explicit RefreshHookScope(const std::shared_ptr<RefreshState>& state);
    ~RefreshHookScope();
    RefreshHookScope(const RefreshHookScope&) = delete;
    RefreshHookScope& operator=(const RefreshHookScope&) = delete;
private:
    std::shared_ptr<RefreshState> state_;
    const std::shared_ptr<RefreshState>* previousState_;
    int (*previousHook_)();
};

/**
 * CONFIGURATION & PERSISTENCE
 * Logic for reading, parsing, and validating user preferences and history.
 */

// Applies configuration key-pairs to the running state
bool readUserConfigUpdates(const std::string& filePath);

// Returns a map of all valid config entries
std::map<std::string, std::string> readUserConfigLists(const std::string& filePath);

// Specific check for UI pagination status
bool paginationSet(const std::string& filePath);

// Validation for history state
bool isHistoryFileEmpty(const std::string& filePath);

/**
 * USER INTERFACE & NAVIGATION
 * Functions responsible for rendering the visual state and managing submenus.
 */

// Visual decorative elements
void printAsciiLogo();
void printMenu();

// Primary navigation logic for the ISO list and scanning
void showIsoManagementMenu(
    std::shared_ptr<RefreshState> state,
    std::vector<std::thread>& backgroundThreads
);

// Secondary navigation logic for settings and global status
void showConversionMenu(
    std::shared_ptr<RefreshState> state
);

/**
 * ASYNCHRONOUS UI MONITORING
 * Threaded workers that manage temporary UI states like status messages.
 */

// Clears the status bar after a timeout if the user is in the Main view
void clearMessageAfterTimeoutInMain(
    int timeoutSeconds,
    std::shared_ptr<RefreshState> state,
    std::atomic<bool>& messageActive,
    std::atomic<bool>& stopMessage
);

// Dedicated monitor thread to react to message clear signals
void monitorAndClearMessage(
    std::shared_ptr<RefreshState> state,
    std::atomic<bool>& messageActive,
    std::atomic<bool>& stopSignal
);

/**
 * EXTERNAL COMMAND INTERFACE
 * Entry point for non-interactive CLI usage.
 */

int handleMountUmountConvertWriteCommands(int argc, char* argv[]);

} // extern "C++"
