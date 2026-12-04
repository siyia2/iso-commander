// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.ops.cpMvRm.cpMvDestPrompt;

import std;

export extern "C++" {
namespace fs = std::filesystem;
/**
 * @struct CpMvPromptContext
 * @brief Holds inputs, prompt configuration, and mutable loop state for copy,
 *        move, and remove prompts.
 */
struct CpMvPromptContext {
	// Inputs
	const std::vector<std::string>& isoFiles;        ///< Candidate ISO file paths or names
	const std::vector<std::vector<int>>& indexChunks; ///< Index chunks used to build the displayed entries

	// Prompt appearance & operation flags
	std::string operationColor;                       ///< ANSI color code for the active operation
	std::string operationDescription;                 ///< Human-readable operation label for prompts
	bool isDelete = false;                            ///< True when performing a delete/remove operation
	bool isCopy = false;                              ///< True when performing a copy operation

	// Mutable state & outputs updated during the prompt loop
	std::string destinationInput;                          ///< Destination directory entered by the user
	bool resetFilterAfterOperation = false;                     ///< Controls post-operation filter reset
	bool filterHistory = false;                       ///< History selector; false for read-only FolderPath recall
	bool deleteAborted = false;                            ///< Set when the user aborts a delete prompt
	bool overwriteExisting = false;                   ///< Allows overwriting existing destination files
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

std::string promptForFileOperation(CpMvPromptContext& ctx);
} // extern "C++"
