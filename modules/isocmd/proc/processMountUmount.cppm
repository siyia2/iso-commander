// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.proc.processMountUmount;

import std;

export extern "C++" {

/// Processes a user selection for Mount or Unmount.
void processInputForMountOrUmount(
    const std::string &input,
    const std::vector<std::string> &files,
    bool &resetFilterAfterOperation,
    bool &verbose,
    bool isUnmount
);

} // extern "C++"
