// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file syncOutput.cpp
 * @brief RAII guard for synchronized terminal output (DEC private mode 2026).
 */

import std;

import isocmd.ui.cli.syncOutput;

/**
 * @brief Begins a synchronized terminal output frame.
 *
 * Emits the opening control sequence so supporting terminals defer visual
 * updates until synchronized output ends. Does not explicitly flush stdout.
 */
SyncOutput::SyncOutput() {

	std::cout << kSyncBegin;

}

/**
 * @brief Ends the synchronized output frame and flushes stdout.
 *
 * Sends the closing control sequence and flushes the stream so supporting
 * terminals can present the completed repaint as a single visual update.
 */
SyncOutput::~SyncOutput() {

	std::cout << kSyncEnd << std::flush;

}
