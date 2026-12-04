// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.proc.processCpMvRm;

import std;

export extern "C++" {

/// Processes a user selection for Copy, Move, or Remove.
void processInputForCpMvRm(
    const std::string &input,
    const std::vector<std::string> &isoFiles,
    const std::string &process,
    bool &resetFilterAfterOperation,
    bool &filterHistory,
    bool &verbose
);

} // extern "C++"
