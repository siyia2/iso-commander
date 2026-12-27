// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file main.cpp
 * @brief Dispatches integration test groups and isolated PTY workflows.
 */

#include "../common/testHarness.h"

import isocmd.frontend.util.editor.lineEditor;

namespace isocmd_tests {
	void resizeChannels();
	void terminalDiagnosticReporting();

	/**
	 * @brief Run the child process for editor hook and terminal restoration.
	 */
	int lineEditorGuardsChild();

	/**
	 * @brief Drive the pseudo-terminal scenario for editor hook and terminal restoration.
	 */
	int lineEditorGuardsTest(const char* binary);

	/**
	 * @brief Exercise background import, deduplication and restart.
	 */
	void backgroundImport();

	/**
	 * @brief Exercise copy, move, delete and failure cleanup.
	 */
	void filesystemOperations();

	/**
	 * @brief Exercise multi-destination move rename optimization.
	 */
	void multiDestinationMoves();

	/**
	 * @brief Exercise copy/move database destination eligibility.
	 */
	void transferDestinationImports();

	/**
	 * @brief Exercise directory traversal and depth.
	 */
	void directoryTraversal();

	/**
	 * @brief Exercise SIGINT cancellation and recovery.
	 */
	void cancellation();

	/** @brief Fail the writes and closes of copy and move destinations. */
	void transferIoFailures();
	/** @brief Verify atomic save failures and interrupted publication. */
	void persistenceFailures();
	/** @brief Check Windows partition budgets. */
	void windowsCapacity();

	/**
	 * @brief Exercise active copy cancellation and recovery.
	 */
	void activeCancellation();
	void killedCopyRecovery();

	/**
	 * @brief Exercise USB writer validation and Windows copy engine.
	 */
	void usbWriter();

	/** @brief Check USB notification delivery, loss and descriptor recovery. */
	void monitorNotifications();

	/**
	 * @brief Exercise Windows copy I/O retries and short transfers.
	 */
	void windowsIoRecovery();

	/**
	 * @brief Exercise Windows double-buffered read/write overlap.
	 */
	void windowsDoubleBuffering();

	/**
	 * @brief Exercise Windows cancellation survives UI reset.
	 */
	void windowsLatchedCancellation();

	/**
	 * @brief Exercise readback cancellation survives UI reset during I/O.
	 */
	void readbackLatchedDuringIo();

	/**
	 * @brief Exercise Windows copy I/O failures, cancellation and recovery.
	 */
	void windowsIoFailures();

	/**
	 * @brief Exercise Windows copy cleanup syscall failures.
	 */
	void windowsCleanupFailures();

	/**
	 * @brief Exercise Windows FAT32 and NTFS direct I/O recovery.
	 */
	void windowsDirectRecovery();

	/** @brief Exercise CCD read errors before and after the end marker. */
	void ccdReadRecovery();

	/**
	 * @brief Exercise Windows FAT32 and NTFS direct writes.
	 */
	void windowsFilesystemWriteModes();

	/**
	 * @brief Exercise Windows FAT32 and NTFS buffered writes.
	 */
	void windowsBufferedWrites();

	/**
	 * @brief Run the child process for input rendering and resizing.
	 */
	int terminalChild();

	/**
	 * @brief Run the child process for search progress and clipping.
	 */
	int searchProgressChild();

	/**
	 * @brief Drive the pseudo-terminal scenario for search progress and clipping.
	 */
	int searchProgressTest(const char* binary);

	/**
	 * @brief Drive the pseudo-terminal scenario for input rendering and resizing.
	 */
	int terminalTest(const char* binary);

	/**
	 * @brief Drive the pseudo-terminal scenario for menu navigation.
	 */
	int menuTest(const char* binary);

	/**
	 * @brief Drive the pseudo-terminal scenario for interactive selection and file operations.
	 */
	int workflowTest(const char* binary);

	/**
	 * @brief Drive the pseudo-terminal scenario for settings validation and persistence.
	 */
	int settingsWorkflowTest(const char* binary);

	/**
	 * @brief Drive the pseudo-terminal scenario for theme changes and palette restoration.
	 */
	int themeWorkflowTest(const char* binary);

	/**
	 * @brief Drive the pseudo-terminal scenario for database import and history.
	 */
	int importWorkflowTest(const char* binary);

	/**
	 * @brief Drive the pseudo-terminal scenario for image discovery and conversion.
	 */
	int conversionWorkflowTest(const char* binary);

	/**
	 * @brief Run the child process for USB mapping and confirmation.
	 */
	int writeUiChild();

	/**
	 * @brief Run the child process for USB progress and cancellation.
	 */
	int progressScreenChild();

	/**
	 * @brief Run the child process for batch progress and final reports.
	 */
	int sharedProgressChild();

	/**
	 * @brief Drive the pseudo-terminal scenario for batch progress and final reports.
	 */
	int sharedProgressTest(const char* binary);

	/**
	 * @brief Drive the pseudo-terminal scenario for USB mapping and confirmation.
	 */
	int writeUiTest(const char* binary);

	/**
	 * @brief Drive the pseudo-terminal scenario for USB progress and cancellation.
	 */
	int progressScreenTest(const char* binary);
} // namespace isocmd_tests

/**
 * @brief Run the integration tests and return their exit status.
 */
int main(int argc, char** argv) {
	editorInitializeLocale();

	using namespace isocmd_tests;
	if (argc == 2) {
		const std::pair<std::string_view, int(*)()> children[] = {
			{"--terminal-child", terminalChild},
			{"--search-progress-child", searchProgressChild},
			{"--editor-guards-child", lineEditorGuardsChild},
			{"--write-ui-child", writeUiChild},
			{"--progress-child", progressScreenChild},
			{"--shared-progress-child", sharedProgressChild},
		};
		for (const auto& [option, run] : children) {
			if (argv[1] == option) {
				return run();
			}
		}
	}
	const std::pair<std::string_view, int(*)(const char*)> selfTests[] = {
		{"--terminal-test", terminalTest},
		{"--search-progress-test", searchProgressTest},
		{"--editor-guards-test", lineEditorGuardsTest},
		{"--write-ui-test", writeUiTest},
		{"--progress-test", progressScreenTest},
		{"--shared-progress-test", sharedProgressTest},
	};
	const std::pair<std::string_view, int(*)(const char*)> menuTests[] = {
		{"--menu-test", menuTest},
		{"--workflow-test", workflowTest},
		{"--settings-workflow-test", settingsWorkflowTest},
		{"--theme-workflow-test", themeWorkflowTest},
		{"--import-workflow-test", importWorkflowTest},
		{"--conversion-workflow-test", conversionWorkflowTest},
	};
	if (argc == 2) {
		for (const auto& [option, run] : selfTests) {
			if (argv[1] == option) {
				return run(argv[0]);
			}
		}
	} else if (argc == 3) {
		for (const auto& [option, run] : menuTests) {
			if (argv[1] == option) {
				return run(argv[2]);
			}
		}
	}
	if (argc != 1) {
		return 2;
	}
	return runTests("integration", {
		{"atomic save failure and recovery", persistenceFailures},
		{"Windows partition budgets", windowsCapacity},
		{"copy, move, delete and failure cleanup", filesystemOperations},
		{"multi-destination move rename optimization", multiDestinationMoves},
		{"copy/move database destination eligibility", transferDestinationImports},
		{"directory traversal and depth", directoryTraversal},
		{"SIGINT cancellation and recovery", cancellation},
		{"active copy cancellation and recovery", activeCancellation},
		{"SIGKILL copy recovery", killedCopyRecovery},
		{"copy and move write and close failures", transferIoFailures},
		{"USB writer validation and Windows copy engine", usbWriter},
		{"USB notification delivery, loss and descriptor recovery", monitorNotifications},
		{"Windows copy I/O retries and short transfers", windowsIoRecovery},
		{"CCD read recovery at end markers", ccdReadRecovery},
		{"Windows double-buffered read/write overlap", windowsDoubleBuffering},
		{"Windows cancellation survives UI reset", windowsLatchedCancellation},
		{"readback cancellation survives UI reset during I/O", readbackLatchedDuringIo},
		{"Windows copy I/O failures, cancellation and recovery", windowsIoFailures},
		{"Windows copy cleanup syscall failures", windowsCleanupFailures},
		{"Windows FAT32 and NTFS direct writes", windowsFilesystemWriteModes},
		{"Windows FAT32 and NTFS buffered writes", windowsBufferedWrites},
		{"Windows FAT32 and NTFS direct I/O recovery", windowsDirectRecovery},
		{"background import, deduplication and restart", backgroundImport},
		{"terminal failure diagnostic reporting", terminalDiagnosticReporting},
		{"resize channel lifecycle, chaining and saturation", resizeChannels}
	});
}
