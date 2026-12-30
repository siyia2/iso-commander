// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file automation.cppm
 * @brief Command-line arguments, input validation and batch execution.
 */

export module isocmd.frontend.cli.automation;

import std;
import isocmd.backend.search.reporting;
import isocmd.backend.ops.shared.results;

/** @brief Select the handler and the options accepted before the first path. */
enum class CliAction { Mount, Umount, Import, Convert, WriteUsb };

/**
 * @brief Stores parsed command-line arguments and action options.
 */
struct ParsedArgs {
	CliAction action = CliAction::Mount;

	/**
	 * @brief Positional arguments that follow the action keyword
	 */
	std::vector<std::string> paths;

	/**
	 * @brief Suppresses informational output and progress messages
	 */
	bool                     silentMode = false;

	/**
	 * @brief w2usb: verify data after writing
	 */
	bool                     verifyUsb  = false;

	/**
	 * @brief c2iso: selected lowercase extensions; empty means all formats
	 */
	std::unordered_set<std::string> conversionExtensions;

	/**
	 * @brief Maximum directory scan depth; -1 means unlimited
	 */
	int                      maxDepth   = -1;

	/** @brief A negative depth option emitted a warning before dispatch. */
	bool depthWarning = false;
};

namespace IsoCli {
	/**
	 * @brief Prints an informational message unless silent mode is enabled.
	 *
	 * @param silentMode Whether informational output should be suppressed.
	 * @param msg        Message to print.
	 */
	void verboseInfo(bool silentMode, std::string_view msg);
	/** @brief Assemble informational text fragments using the shared display buffer helper. */
	void verboseInfo(bool silentMode, std::initializer_list<std::string_view> parts);

	/**
	 * @brief Prints a warning message unless silent mode is enabled.
	 *
	 * @param silentMode Whether warning output should be suppressed.
	 * @param msg        Warning message to print.
	 * @param afterOutput Whether a previous announcement or warning needs a line ending.
	 */
	void verboseWarn(bool silentMode, std::string_view msg, bool afterOutput = true);

	/**
	 * @brief Prints a warning message with an optional associated path.
	 *
	 * @param silentMode Whether warning output should be suppressed.
	 * @param reason     Warning message or reason.
	 * @param path       Optional path associated with the warning.
	 */
	void warnMsg(bool silentMode, std::string_view reason, std::string_view path = "");
	/** @brief Report a filesystem exception with its operand unless silent mode is active. */
	void warnFilesystemError(bool silentMode, std::string_view prefix, const std::filesystem::filesystem_error& error, std::string_view path);

	/**
	 * @brief Prints an error message.
	 *
	 * @param msg Error message to print.
	 */
	void errMsg(std::string_view msg);
} // namespace IsoCli

/**
 * @brief Executes the non-interactive mount operation.
 *
 * @param args Parsed command-line arguments.
 * @return Operation exit status.
 */
int handleMount(const ParsedArgs& args);

/** @brief Import ISO paths into the database without mounting them. */
int handleImport(const ParsedArgs& args);

/**
 * @brief Executes the non-interactive unmount operation.
 *
 * @param args Parsed command-line arguments.
 * @return Operation exit status.
 */
int handleUmount(const ParsedArgs& args);

/**
 * @brief Run the command-line conversion batch and return its exit status.
 */
int handleConvert(const ParsedArgs& args);

/**
 * @brief Validate the requested device mappings and run the USB batch in the selected display mode.
 */
int handleWriteUsb(const ParsedArgs& args);

/**
 * @brief Primary entry point for handling non-interactive commands.
 */
export int handleCliOps(int argc, char* argv[]);

namespace IsoCli {
	/** @brief Follow explicit directory roots, but never treat a final file link as an image. */
	std::filesystem::file_status imageOperandStatus(const std::filesystem::path& path);

	/** @brief Print grouped diagnostics and final counts after the batch drains. */
	void printSummary(std::string_view operation, const OperationResultCounts& counts);
	/** @brief Deduplicate accepted command operands before scheduling. */
	using InputSet = std::unordered_set<std::string>;

	/** @brief Announce distinct roots and report traversal diagnostics after the search. */
	void scanRoots(const ParsedArgs& args, std::vector<std::string>& roots, bool& hasErrors,
		const std::function<void(const SearchCallbacks&)>& search);

	/**
	 * @brief Collect distinct eligible input paths and report invalid operands separately.
	 */
	bool collectInputs(const ParsedArgs& args, InputSet& files, bool& hasErrors,
		bool (*accept)(const std::filesystem::path&), std::string_view invalid,
		bool* noScanDir = nullptr);

	/**
	 * @brief Report the number of inputs and the requested action.
	 */
	void announceBatch(bool silent, std::size_t count, std::string_view item, std::string_view verb);

	/**
	 * @brief Run the shared CLI mount or unmount lifecycle after path validation.
	 */
	int executeMountBatch(const ParsedArgs& args, const InputSet& paths, bool hasErrors, const char* emptyMessage);
} // namespace IsoCli
