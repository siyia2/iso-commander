// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cmdAutomation.cpp
 * @brief Command-line argument parsing and action dispatch.
 */

module isocmd.cli.cmdAutomation;

import std;
import isocmd.platform.posix;
import isocmd.converters.shared.imageFormat;
import isocmd.infra.cancellation;
import isocmd.app.execMode;
import isocmd.input.terminalControl;

// ─── Argument parsing ────────────────────────────────────────────────────────

using namespace IsoCli;

/**
 * @brief Print an argument diagnostic and return false to stop parsing.
 */
static bool rejectOption(const std::string& message) {

	errMsg(message);
	return false;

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

	if (isFlag(arg)) return rejectOption("Option '" + arg + "' must follow the action keyword.");
	if (isOptionLike(arg)) return rejectOption("Unknown option '" + arg + "'.");
	if (arg == "c2iso") out.action = CliAction::Convert;
	else if (arg == "w2usb") out.action = CliAction::WriteUsb;
	else if (arg == "mount") out.action = CliAction::Mount;
	else if (arg == "umount" || arg == "unmount") out.action = CliAction::Umount;
	else
		return rejectOption("Unknown action: '" + arg + "'.");
	return true;

}

static std::optional<int> depthValue(const char* value) {
	char* end = nullptr;
	const int saved = std::exchange(posix::error(), 0);
	const auto depth = std::strtol(value, &end, 10);
	const int error = std::exchange(posix::error(), saved);
	if (end == value || *end || error == posix::kERANGE || !std::in_range<int>(depth))
		return {};
	return static_cast<int>(depth);
}

/**
 * @brief Validate a depth argument against the selected action and store the parsed limit.
 */
static bool parseDepthOption(const std::string& arg, ParsedArgs& out) {

	if (out.action == CliAction::WriteUsb || out.action == CliAction::Umount)
		return rejectOption("Option '" + arg + "' is only supported by mount and c2iso.");
	const auto depth = depthValue(arg.c_str() + 2);
	if (!depth)
		return rejectOption("Invalid depth option: '" + arg + "'.");
	if (*depth < 0)
		warnMsg(out.silentMode, "Negative depth; using unlimited depth.", "");
	out.maxDepth = std::max(-1, *depth);
	return true;

}

/**
 * @brief Apply one option or report why the selected action rejects it.
 */
static bool parseOption(const std::string& arg, ParsedArgs& out) {

	if (!isFlag(arg)) return rejectOption("Unknown option '" + arg + "'.");
	if (!out.paths.empty()) return rejectOption("Option '" + arg + "' must precede all paths.");
	if (arg == "--silent") return true;
	if (isConversionFlag(arg)) {
		if (out.action != CliAction::Convert)
			return rejectOption("Option '" + arg + "' is only supported by c2iso.");
		out.conversionExtensions.insert(arg.substr(2));
		return true;
	}
	if (arg != "--verify") return parseDepthOption(arg, out);
	if (out.action != CliAction::WriteUsb)
		return rejectOption("Option '--verify' is only supported by w2usb.");
	out.verifyUsb = true;
	return true;
}

/**
 * @brief The caller checks argc. Only the leading option group may silence depth warnings.
 */
static bool parseArgs(int argc, char* argv[], ParsedArgs& out) {

	if (!parseAction(argv[1], out)) return false;
	for (int i = 2; i < argc && isOptionLike(argv[i]); ++i)
		if (std::string_view(argv[i]) == "--silent")
			out.silentMode = true;
	for (int i = 2; i < argc; ++i) {
		const std::string_view arg = argv[i];
		if (isOptionLike(arg)) {
			if (!parseOption(argv[i], out)) return false;
		} else {
			if (out.action == CliAction::WriteUsb && !out.paths.empty() && !arg.starts_with("/dev/") &&
				out.paths.back().starts_with("/dev/"))
				return rejectOption("w2usb: ISO paths must precede device paths.");
			out.paths.emplace_back(arg);
		}
	}

	return true;

}

// ─── Entry point ─────────────────────────────────────────────────────────────

/**
 * @brief Primary entry point for handling mount/umount/convert/write CLI commands.
 *
 * Parses arguments via parseArgs(), then dispatches to handleMount(),
 * handleUmount(), or (with c2iso / w2usb) handleConvert() / handleWriteUsb().
 *
 * @param argc Argument count from main.
 * @param argv Argument vector from main.
 * @return int 0 on success, 1 on error.
 */
int handleMountUmountConvertWriteCommands(int argc, char* argv[]) {

	setupSignalHandlerCancellations();
	GlobalState::g_operationCancelled.store(false);
	GlobalState::isNonInteractive.store(true);

	if (argc < 2) {
		errMsg("No arguments provided.");
		return 1;
	}

	ParsedArgs args;
	if (!parseArgs(argc, argv, args)) return 1;
	if (args.action == CliAction::Convert) return handleConvert(args);

	if (args.action == CliAction::WriteUsb) return handleWriteUsb(args);

	return args.action == CliAction::Mount ? handleMount(args) : handleUmount(args);
}
