// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file usb.cpp
 * @brief Render USB mapping and validation diagnostics.
 */

module isocmd.frontend.util.display.diagnostics;

import std;
import isocmd.backend.app.mode;
import isocmd.backend.write2usb.device.pairValidation;
import isocmd.backend.units.size;
import isocmd.frontend.util.display.themes;
import isocmd.backend.text.strings;

namespace {
	/** @brief Render mapping parser errors without changing their trailing palette state. */
	std::string formatUsbMappingError(const WriteTheme& wt, const UsbValidationRecord& record) {
		std::string_view label, suffix;
		switch (record.error) {
			case UsbValidationError::InvalidPair: label = "Invalid pair format: "; break;
			case UsbValidationError::InvalidIndex: label = "Invalid index: "; break;
			case UsbValidationError::IndexOutOfRange: label = "Invalid index "; break;
			case UsbValidationError::InvalidDevicePath: label = "Invalid device path: "; break;
			case UsbValidationError::DeviceNotFound: label = "Device not found: "; break;
			case UsbValidationError::DuplicateDevice: label = "Device "; suffix = " used multiple times"; break;
			case UsbValidationError::MissingMapping: label = "Missing mapping for ISO "; break;
			default: return {};
		}
		std::string message;
		appendText(message, {wt.warnLabel, label, "'", wt.errLabel, terminalText(record.value), wt.warnLabel, "'", suffix});
		return message;
	}

	/** @brief Render capacity details with the existing alignment and palette. */
	std::string formatUsbCapacity(const WriteTheme& wt, const UsbValidationRecord& record) {
		std::string message;
		appendText(message, {wt.errLabel, "ISO exceeds target device capacity:\n"});
		auto sizeLabel = [&](std::string_view label, std::string_view size) {
			appendText(message, {wt.errLabel, label, wt.sizeCol, size, " ", wt.editorResetCol,
				UI::Palette::DimGray, "("});
		};
		sizeLabel("    ISO    = ", formatFileSize(record.isoSize));
		appendText(message, {wt.fileCol, terminalText(record.isoFilename), UI::Palette::DimGray, ")\n"});
		sizeLabel("    Device = ", formatFileSize(record.deviceSize));
		appendText(message, {wt.warnLabel, terminalText(record.value), wt.infoLabel, " <", terminalText(record.driveName), ">",
			UI::Palette::DimGray, ")", wt.editorResetCol});
		return message;
	}
} // namespace

/** @brief Render USB validation records without performing device queries. */
std::string formatUsbValidationDiagnostic(const UsbValidationRecord& record) {
	const auto wt = getWriteTheme();
	std::string message;
	std::string_view suffix;
	switch (record.error) {
		case UsbValidationError::RootRequired:
			appendText(message, {wt.errLabel, "Root privileges are required", wt.editorResetCol});
			return message;
		case UsbValidationError::IdentityChanged: return "Device validation failed";
		case UsbValidationError::MappingsChanged: return "Device mappings changed; select the devices again";
		case UsbValidationError::NotRemovable: suffix = " is not a removable USB block device"; break;
		case UsbValidationError::Draining: suffix = " is still draining a cancelled write"; break;
		case UsbValidationError::Mounted: suffix = " or its partitions are mounted"; break;
		case UsbValidationError::Busy: suffix = " has pending kernel-level tasks"; break;
		case UsbValidationError::SizeUnavailable:
			appendText(message, {wt.errLabel, "Failed to get size for ", wt.errPath, "'", terminalText(record.value), "'", wt.editorResetCol});
			return message;
		case UsbValidationError::CapacityExceeded: return formatUsbCapacity(wt, record);
		default: return formatUsbMappingError(wt, record);
	}
	appendText(message, {wt.errPath, "'", terminalText(record.value), "'", wt.editorResetCol, wt.errLabel, suffix, wt.editorResetCol});
	return message;
}

namespace UsbDiagnosticPresentation {
	/**
	 * @brief Builds a themed error message that has no associated path.
	 *
	 * - @p wt  Active write theme.
	 * - @p msg Message text (e.g. "Root privileges are required").
	 * @return The message prefixed with the error label colour and terminated
	 *         with a colour reset.
	 */
	std::string plainErr(const WriteTheme& wt, const std::string& msg) {
		std::string result;
		appendText(result, {wt.errLabel, msg, wt.editorResetCol});
		return result;
	}

	/**
	 * @brief Builds a themed error message of the form "'<path>' <message>".
	 *
	 * The path is rendered in the theme's path colour and the message in the
	 * error label colour.
	 *
	 * - @p wt   Active write theme.
	 * - @p path Path to display, quoted, at the start of the message.
	 * - @p msg  Message text; include a leading space (e.g. " is not an ISO file").
	 * @return The fully coloured message string.
	 */
	std::string pathErr(const WriteTheme& wt, const std::string& path, const std::string& msg) {
		std::string s;
		appendText(s, {wt.errPath, "'", terminalText(path), "'", wt.editorResetCol, wt.errLabel, msg, wt.editorResetCol});
		return s;
	}

	/**
	 * @brief Prints a themed "Validation errors:" block to stderr.
	 *
	 * Each entry is printed as an indented bullet. Entries are expected to be
	 * already themed (see plainErr and pathErr). Single-line CLI diagnostics
	 * receive a terminating period; interactive messages and multiline
	 * capacity details retain their original presentation.
	 *
	 * - @p wt   Active write theme.
	 * - @p errs Pre-formatted error messages.
	 */
	void printValidationErrors(const WriteTheme& wt, const std::vector<std::string>& errs) {
		std::cerr << "\n" << wt.errLabel << "Validation errors:" << wt.editorResetCol << wt.bold << "\n";
		const bool nonInteractive = GlobalState::isNonInteractive.load();
		for (const auto& e : errs) {
			std::cerr << " \u2022 ";
			// Insert punctuation before the trailing palette reset, not after it.
			std::string_view message = e;
			if (nonInteractive && message.find('\n') == std::string_view::npos &&
				message.ends_with(wt.editorResetCol)) {
				message.remove_suffix(wt.editorResetCol.size());
				std::cerr << message;
				if (!message.empty() && message.back() != '.') {
					std::cerr << '.';
				}
				std::cerr << wt.editorResetCol;
			} else {
				std::cerr << e;
			}
			std::cerr << wt.bold << "\n";
		}
		std::cerr << wt.editorResetCol << (nonInteractive ? "\n" : "");
	}
} // namespace UsbDiagnosticPresentation
