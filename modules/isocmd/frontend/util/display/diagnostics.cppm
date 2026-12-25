// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file diagnostics.cppm
 * @brief Shared CLI and TUI operation diagnostic rendering.
 */

export module isocmd.frontend.util.display.diagnostics;

import std;
import isocmd.backend.config.settings;
import isocmd.frontend.util.display.themes;
import isocmd.backend.write2usb.device.pairValidation;
import isocmd.backend.ops.mounts.records;
import isocmd.backend.ops.shared.diagnostics;

/** @brief Render a structured transfer diagnostic using current display preferences. */
export std::string formatTransferDiagnostic(const diagnostics::TransferRecord& record);

/** @brief Emit sorted, distinct mount lines for the selected outcome. */
export void forEachMountLine(MountRecKind kind, const std::function<void(std::string_view)>& fn);

/** @brief Emit sorted, distinct unmount lines for the selected outcome. */
export void forEachUmountLine(bool completed, const std::function<void(std::string_view)>& fn);

/** @brief Render a conversion outcome using current display preferences. */
export std::string formatConversionDiagnostic(const diagnostics::ConversionRecord& record);

/** @brief Deduplicate formatted conversion outcomes together with legacy messages. */
export void collectConversionDiagnostics(std::unordered_set<std::string>& completed,
	std::unordered_set<std::string>& failed, std::unordered_set<std::string>& skipped);

/** @brief Render a structured USB validation failure using the active write palette. */
export std::string formatUsbValidationDiagnostic(const UsbValidationRecord& record);

export namespace UsbDiagnosticPresentation {
	/**
	 * @brief Builds a themed error message that has no associated path.
	 *
	 * @param wt  Active write theme supplying the label and reset colours.
	 * @param msg Message text (e.g. "Root privileges are required").
	 * @return The message prefixed with the error label colour and terminated
	 *         with a colour reset.
	 */
	std::string plainErr(const UI::WriteTheme& wt, const std::string& msg);

	/**
	 * @brief Builds a themed error message of the form "'<path>' <message>".
	 *
	 * @param wt   Active write theme.
	 * @param path Path to display, quoted, at the start of the message.
	 * @param msg  Message text; include a leading space (e.g. " is not an ISO file").
	 * @return The fully coloured message string.
	 */
	std::string pathErr(const UI::WriteTheme& wt, const std::string& path, const std::string& msg);

	/**
	 * @brief Prints a themed "Validation errors:" block to stderr.
	 *
	 * @param wt   Active write theme.
	 * @param errs Pre-formatted error messages, printed as indented bullets.
	 */
	void printValidationErrors(const UI::WriteTheme& wt, const std::vector<std::string>& errs);
} // namespace UsbDiagnosticPresentation

/** @brief Render a configuration persistence diagnostic. */
export std::string formatConfigDiagnostic(const ConfigDiagnostic& record);
