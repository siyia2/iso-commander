// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.write2usb.util.formatting;

import std;
import isocmd.write2usb.util.writeState;

export extern "C++" {
// --- Filesystem & Formatting Utilities ---

/**
 * Formats a byte count using powers of 1024, labelled KB, MB or GB.
 */
std::string formatFileSize(std::uint64_t size);

/**
 * Formats a speed in MiB/s with one decimal place, labelled MB/s or KB/s.
 */
std::string formatSpeed(double mbPerSec);


} // extern "C++"
