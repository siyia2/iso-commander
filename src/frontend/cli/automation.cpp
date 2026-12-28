// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file automation.cpp
 * @brief Command-line argument parsing and action dispatch.
 */

module isocmd.frontend.cli.automation;

import std;
import isocmd.backend.text.strings;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.infra.cancellation;
import isocmd.backend.app.mode;
import isocmd.frontend.util.terminal.control;

/**
 * Argument parsing
 */

using namespace IsoCli;

/**
 * @brief Print an argument diagnostic and return false to stop parsing.
 */
static bool rejectOption(std::string_view message) {
	errMsg(message);
	return false;
}

/** @brief Assemble an argument diagnostic without chained temporary strings. */
static bool rejectOption(std::string_view prefix, std::string_view arg, std::string_view suffix) {
	std::string message;
	appendText(message, {prefix, terminalText(arg), suffix});
	return rejectOption(message);
}

/**
 * @brief Check for a leading dash while accepting a lone dash as an operand.
 */
static bool isOptionLike(std::string_view arg) { return arg.size() > 1 && arg.front() == '-'; }

/**
 * @brief Recognize a supported conversion extension flag.
 */
static bool isConversionFlag(std::string_view arg) {
	return arg.starts_with("--") && conversionFormat(arg.substr(2)).has_value();
}

/**
 * @brief Recognize silent, verification, depth and conversion format options.
 */
static bool isFlag(std::string_view arg) {
	return arg == "--silent" || arg == "--verify" || arg.starts_with("-d") || isConversionFlag(arg);
}

/**
 * @brief Normalize the action name and select its mode before parsing options.
 */
static bool parseAction(const std::string& arg, ParsedArgs& out) {
	if (isFlag(arg)) {
		return rejectOption("Option '", arg, "' must follow the action keyword.");
	}
	if (isOptionLike(arg)) {
		return rejectOption("Unknown option '", arg, "'.");
	}
	if (arg == "c2iso") {
		out.action = CliAction::Convert;
	} else if (arg == "w2usb") {
		out.action = CliAction::WriteUsb;
	} else if (arg == "import") {
		out.action = CliAction::Import;
	} else if (arg == "mount") {
		out.action = CliAction::Mount;
	} else if (arg == "umount" || arg == "unmount") {
		out.action = CliAction::Umount;
	} else {
		return rejectOption("Unknown action: '", arg, "'.");
	}
	return true;
}

/**
 * @brief Validate a depth argument against the selected action and store the parsed limit.
 */
static bool parseDepthOption(const std::string& arg, ParsedArgs& out) {
	if (out.action == CliAction::WriteUsb || out.action == CliAction::Umount) {
		return rejectOption("Option '", arg, "' is only supported by mount, import and c2iso.");
	}
	const auto value = arg.substr(2);
	try {
		std::size_t parsed = 0;
		const int depth = std::stoi(value, &parsed);
		if (parsed != value.size()) {
			throw std::invalid_argument("invalid depth");
		}

		if (depth < 0) {
			out.depthWarning = !out.silentMode;
			warnMsg(out.silentMode,
				"Negative depth; using unlimited depth.", "");
		}
		out.maxDepth = depth < 0 ? -1 : depth;
	} catch (const std::exception&) {
		return rejectOption("Invalid depth option: '", arg, "'.");
	}
	return true;
}

/**
 * @brief Apply one option or report why the selected action rejects it.
 */
static bool parseOption(const std::string& arg, ParsedArgs& out) {
	if (!isFlag(arg)) {
		return rejectOption("Unknown option '", arg, "'.");
	}
	if (!out.paths.empty()) {
		return rejectOption("Option '", arg, "' must precede all paths.");
	}
	if (arg == "--silent") {
		return true;
	}
	if (isConversionFlag(arg)) {
		if (out.action != CliAction::Convert) {
			return rejectOption("Option '", arg, "' is only supported by c2iso.");
		}
		out.conversionExtensions.insert(arg.substr(2));
		return true;
	}
	if (arg != "--verify") {
		return parseDepthOption(arg, out);
	}
	if (out.action != CliAction::WriteUsb) {
		return rejectOption("Option '--verify' is only supported by w2usb.");
	}
	out.verifyUsb = true;
	return true;
}

/** @brief Reserve the bare all keyword for a complete unmount request. */
static bool validateOperands(const ParsedArgs& args) {
	if (args.action == CliAction::Umount && args.paths.size() > 1 && std::ranges::contains(args.paths, "all")) {
		return rejectOption("'all' must be used as the sole unmount argument.");
	}
	return true;
}

/**
 * @brief The caller checks argc. Only the leading option group may silence depth warnings.
 */
static bool parseArgs(int argc, char* argv[], ParsedArgs& out) {
	if (!parseAction(argv[1], out)) {
		return false;
	}
	for (int i = 2; i < argc && isOptionLike(argv[i]); ++i) {
		if (std::string_view(argv[i]) == "--silent") {
			out.silentMode = true;
		}
	}
	// The argument count bounds the number of operands; avoid repeated growth.
	out.paths.reserve(static_cast<std::size_t>(argc - 2));
	for (int i = 2; i < argc; ++i) {
		const std::string_view arg = argv[i];
		if (isOptionLike(arg)) {
			if (!parseOption(argv[i], out)) {
				return false;
			}
		} else {
			if (out.action == CliAction::WriteUsb && !out.paths.empty() && !arg.starts_with("/dev/") &&
				out.paths.back().starts_with("/dev/")) {
				return rejectOption("w2usb: ISO paths must precede device paths.");
			}
			out.paths.emplace_back(arg);
		}
	}

	return validateOperands(out);
}

/**
 * Entry point
 */

/**
 * @brief Parse arguments and dispatch the selected CLI action.
 *
 * @param argc Argument count from main.
 * @param argv Argument vector from main.
 * @return int 0 on success, 1 on error.
 */
int handleCliOps(int argc, char* argv[]) {
	setupSignalHandlerCancellations();
	GlobalState::g_operationCancelled.store(false);
	GlobalState::isNonInteractive.store(true);

	if (argc < 2) {
		errMsg("No arguments provided.");
		return 1;
	}

	ParsedArgs args;
	if (!parseArgs(argc, argv, args)) {
		return 1;
	}
	if (args.action == CliAction::Import) {
		return handleImport(args);
	}
	if (args.action == CliAction::Convert) {
		return handleConvert(args);
	}

	if (args.action == CliAction::WriteUsb) {
		return handleWriteUsb(args);
	}

	return args.action == CliAction::Mount ? handleMount(args) : handleUmount(args);
}
