// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file
 * @brief Registers and runs the unit test groups.
 */

#include "common/testHarness.h"

namespace isocmd_tests {

	void filterGrammar();
	void filterRandom();
	void selection();
	void compactVerboseResults();
	void sortingAndViews();
	void configuration();
	void themes();
	void textWidth();
	void textWidthEdges();
	void isoNameWidth();
	void rowWidth();
	void listRendering();
	void paginationCommands();
	void isoDetection();
	void progressAndBuffer();
	void checksumVerification();
	void latchedReadbackCancellation();
	void threadPool();
	void taskLifetime();
	void database();
	void searchBackends();
	void deviceDiscovery();
	void usbBusyIndicators();
	void usbBusyValidation();
	void usbInflightParsing();
	void historyPersistence();
	void writeTelemetry();
	void atomicScopeGuards();
	void selectionScopeGuards();
	void usbMappingValidation();
	void usbMappingCompletion();
}

int main() {

	using namespace isocmd_tests;
	return runTests("unit", {
		{"filter grammar", filterGrammar}, {"randomized filter oracle", filterRandom},
		{"selection parsing", selection},
		{"compact mount and unmount results", compactVerboseResults}, {"natural sorting and views", sortingAndViews},
		{"configuration and self-repair", configuration}, {"themes", themes},
		{"shared text width", textWidth}, {"text width edge cases", textWidthEdges},
		{"USB ISO filename width", isoNameWidth}, {"list row width", rowWidth},
		{"ISO signature detection", isoDetection},
		{"progress state and aligned buffers", progressAndBuffer},
		{"CRC-64 and readback verification", checksumVerification},
		{"latched readback cancellation and progress moves", latchedReadbackCancellation},
		{"thread pool stress and shutdown", threadPool},
		{"move-only task ownership and lifetime", taskLifetime},
		{"database persistence and concurrent updates", database},
		{"headless search backends and notifications", searchBackends},
		{"USB discovery and mount classification", deviceDiscovery},
		{"USB mounted and busy indicators", usbBusyIndicators},
		{"USB busy rejection in interactive and CLI modes", usbBusyValidation},
		{"USB in-flight counter parsing", usbInflightParsing},
		{"line-editor history persistence and limits", historyPersistence},
		{"list rendering, pagination and pending indices", listRendering},
		{"pagination command boundaries and jumps", paginationCommands},
		{"USB speed, stall and progress telemetry", writeTelemetry},
		{"USB mapping grammar and validation", usbMappingValidation},
		{"USB mapping assignment-aware completion", usbMappingCompletion},
		{"atomic scope guards, nesting and release", atomicScopeGuards},
		{"selection scope cleanup and unwinding", selectionScopeGuards},
	});

}
