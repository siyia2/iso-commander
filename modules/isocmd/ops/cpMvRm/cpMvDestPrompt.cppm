// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cpMvDestPrompt.cppm
 * @brief Destination prompts and overwrite options for copy and move operations.
 */

export module isocmd.ops.cpMvRm.cpMvDestPrompt;

import std;

export {
	namespace fs = std::filesystem;

	/**
	 * @brief Holds inputs, prompt configuration, and mutable loop state for copy,
	 *
	 * @struct CpMvPromptContext
	 *        move, and remove prompts.
	 */
	struct CpMvPromptContext {
		// Inputs
		/**
		 * @brief Candidate ISO file paths or names
		 */
		const std::vector<std::string>& isoFiles;

		/**
		 * @brief Index chunks used to build the displayed entries
		 */
		const std::vector<std::vector<int>>& indexChunks;

		// Prompt appearance & operation flags
		/**
		 * @brief ANSI color code for the active operation
		 */
		std::string operationColor;

		/**
		 * @brief Human-readable operation label for prompts
		 */
		std::string operationDescription;

		/**
		 * @brief True when performing a delete/remove operation
		 */
		bool isDelete = false;

		/**
		 * @brief True when performing a copy operation
		 */
		bool isCopy = false;

		// Mutable state & outputs updated during the prompt loop
		/**
		 * @brief Destination directory entered by the user
		 */
		std::string destinationInput;

		/**
		 * @brief Controls post-operation filter reset
		 */
		bool resetFilterAfterOperation = false;

		/**
		 * @brief History selector; false for read-only FolderPath recall
		 */
		bool filterHistory = false;

		/**
		 * @brief Set when the user aborts a delete prompt
		 */
		bool deleteAborted = false;

		/**
		 * @brief Allows overwriting existing destination files
		 */
		bool overwriteExisting = false;
	};

	/**
	 * @brief Builds formatted display entries for the selected ISO files.
	 *
	 * Shared by the copy/move destination prompt and the remove confirmation.
	 */
	std::vector<std::string> generateIsoEntries(
		const std::vector<std::vector<int>>& indexChunks,
		const std::vector<std::string>& isoFiles
	);

	/**
	 * @brief Collect destination paths and overwrite preferences for a transfer.
	 */
	std::string promptForFileOperation(CpMvPromptContext& ctx);
}
