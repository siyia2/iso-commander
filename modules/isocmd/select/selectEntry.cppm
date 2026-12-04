// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.select.selectEntry;

import std;

export extern "C++" {

struct RefreshState;

/// Opens the interactive ISO selection screen.
void selectForIsoFiles(const std::string& operation,
                       std::vector<std::thread>& backgroundThreads,
                       std::shared_ptr<RefreshState> refreshState);

/// Opens the interactive image selection screen for conversion.
void selectForImageFiles(const std::string& fileType, std::vector<std::string>& files,
                         bool& list, std::shared_ptr<RefreshState> state);

} // extern "C++"
