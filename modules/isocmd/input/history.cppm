// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.input.history;

import std;

export {

enum class HistoryKind { FolderPath, FilterTerm };

void loadHistory(HistoryKind kind);
void saveHistory(HistoryKind kind);
void clearHistory(const std::string& inputSearch,
				  const std::function<void()>& repaintHeader);

// Validation for history state
bool isHistoryFileEmpty(const std::string& filePath);

}
