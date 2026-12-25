// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file syncOutput.cpp
 * @brief RAII guard for synchronized terminal output (DEC private mode 2026).
 */

module isocmd.frontend.common.terminal.syncOutput;

import std;


namespace {
	thread_local std::size_t frameDepth = 0;
	thread_local std::size_t frameGeneration = 0;
} // namespace

/**
 * @brief Begins a synchronized terminal output frame.
 *
 * Emits the opening control sequence so supporting terminals defer visual
 * updates until synchronized output ends. Does not explicitly flush stdout.
 */
SyncOutput::SyncOutput() : generation_(frameGeneration) {
	if (frameDepth++ == 0 && kUseSynchronizedOutput) {
		std::cout << kSyncBegin;
	}
}

/**
 * @brief Ends the synchronized output frame and flushes stdout.
 *
 * Sends the closing control sequence and flushes the stream so supporting
 * terminals can present the completed repaint as a single visual update.
 */
SyncOutput::~SyncOutput() {
	if (generation_ != frameGeneration) {
		return;
	}
	if (--frameDepth == 0 && kUseSynchronizedOutput) {
		std::cout << kSyncEnd << std::flush;
	}
}

/**
 * @brief End the current synchronized frame before the editor waits for input.
 */
void SyncOutput::commitPending() {
	if (frameDepth == 0) {
		return;
	}
	frameDepth = 0;
	++frameGeneration;
	if (kUseSynchronizedOutput) {
		std::cout << kSyncEnd << std::flush;
	}
}
