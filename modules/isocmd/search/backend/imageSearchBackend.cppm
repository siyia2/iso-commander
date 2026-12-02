// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.search.backend.imageSearchBackend;

import std;

export extern "C++" {
std::vector<std::string> findFiles(const std::vector<std::string>& inputPaths,
                                   std::unordered_set<std::string>& fileNames,
                                   int& currentCacheOld, const std::string& mode,
                                   const std::function<void(const std::string&, const std::string&)>& callback,
                                   std::unordered_set<std::string>& processedErrorsFind,
                                   std::atomic<std::size_t>& totalFiles);
} // extern "C++"
