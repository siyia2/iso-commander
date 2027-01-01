// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file main.cpp
 * @brief Registers and runs the unit test groups.
 */

#include "common/testHarness.h"

namespace isocmd_tests {
	int ownershipEnvironmentTest(const char* uid, const char* gid);

	/**
	 * @brief Exercise filter grammar.
	 */
	void filterGrammar();

	/**
	 * @brief Exercise randomized filter oracle.
	 */
	void filterRandom();

	/**
	 * @brief Exercise selection parsing.
	 */
	void selection();

	/** @brief Check the authenticated batch input format without invoking sudo. */
	void elevationBatch();

	/**
	 * @brief Exercise compact mount and unmount results.
	 */
	void compactVerboseResults();

	/**
	 * @brief Exercise natural sorting and views.
	 */
	void sortingAndViews();

	/**
	 * @brief Exercise configuration and self-repair.
	 */
	void configuration();

	/**
	 * @brief Exercise themes.
	 */
	void themes();

	/**
	 * @brief Exercise shared text width.
	 */
	void textWidth();

	/**
	 * @brief Exercise text width edge cases.
	 */
	void textWidthEdges();

	/**
	 * @brief Exercise USB ISO filename width.
	 */
	void isoNameWidth();

	/**
	 * @brief Exercise list row width.
	 */
	void rowWidth();

	/**
	 * @brief Exercise list rendering, pagination and pending indices.
	 */
	void listRendering();

	/**
	 * @brief Exercise pagination command boundaries and jumps.
	 */
	void paginationCommands();

	/**
	 * @brief Exercise ISO signature detection.
	 */
	void isoType();

	/**
	 * @brief Exercise progress state and aligned buffers.
	 */
	void progressAndBuffer();

	/**
	 * @brief Exercise CRC-64 and readback verification.
	 */
	void checksumVerification();

	/**
	 * @brief Exercise latched readback cancellation and progress moves.
	 */
	void latchedReadbackCancellation();

	/**
	 * @brief Exercise thread pool stress and shutdown.
	 */
	void threadPool();

	/**
	 * @brief Exercise move-only task ownership and lifetime.
	 */
	void taskLifetime();

	/**
	 * @brief Exercise database persistence and concurrent updates.
	 */
	void database();

	/**
	 * @brief Exercise headless search backends and notifications.
	 */
	void searchBackends();

	/** @brief Exercise the filesystem symlink policy. */
	void symlinkPolicy();

	/**
	 * @brief Exercise USB discovery and mount classification.
	 */
	void deviceDiscovery();

	/** @brief Check USB event filtering and refresh deadlines. */
	void deviceMonitor();

	/**
	 * @brief Exercise USB mounted and busy indicators.
	 */
	void usbBusyIndicators();

	/**
	 * @brief Exercise USB busy rejection in interactive and CLI modes.
	 */
	void usbBusyValidation();

	/**
	 * @brief Exercise USB in-flight counter parsing.
	 */
	void usbInflightParsing();

	/**
	 * @brief Exercise line-editor history persistence and limits.
	 */
	void historyPersistence();

	/**
	 * @brief Exercise USB speed, stall and progress telemetry.
	 */
	void writeTelemetry();

	/**
	 * @brief Exercise atomic scope guards, nesting and release.
	 */
	void atomicScopeGuards();

	/**
	 * @brief Exercise selection scope cleanup and unwinding.
	 */
	void selectionScopeGuards();

	/**
	 * @brief Exercise USB mapping grammar and validation.
	 */
	void usbMappingValidation();

	/**
	 * @brief Exercise USB mapping assignment-aware completion.
	 */
	void usbMappingCompletion();
} // namespace isocmd_tests

/**
 * @brief Run the unit tests and return their exit status.
 */
int main(int argc, char** argv) {
	if (argc == 4 && std::string_view(argv[1]) == "--ownership-environment") {
		return isocmd_tests::ownershipEnvironmentTest(argv[2], argv[3]);
	}
	if (argc != 1) {
		return 2;
	}

	using namespace isocmd_tests;
	return runTests("unit", {
								{"filter grammar", filterGrammar}, {"randomized filter oracle", filterRandom},
								{"selection parsing", selection},
								{"interactive privilege batches", elevationBatch},
								{"compact mount and unmount results", compactVerboseResults}, {"natural sorting and views", sortingAndViews},
								{"configuration and self-repair", configuration}, {"themes", themes},
								{"shared text width", textWidth}, {"text width edge cases", textWidthEdges},
								{"USB ISO filename width", isoNameWidth}, {"list row width", rowWidth},
								{"ISO signature detection", isoType},
								{"progress state and aligned buffers", progressAndBuffer},
								{"CRC-64 and readback verification", checksumVerification},
								{"latched readback cancellation and progress moves", latchedReadbackCancellation},
								{"thread pool stress and shutdown", threadPool},
								{"move-only task ownership and lifetime", taskLifetime},
								{"database persistence and concurrent updates", database},
								{"headless search backends and notifications", searchBackends},
								{"symlink policy", symlinkPolicy},
								{"USB discovery and mount classification", deviceDiscovery},
								{"USB event filtering and refresh deadlines", deviceMonitor},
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
