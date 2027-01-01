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
		appendText(message, {wt.warning, label, "'", wt.failure, terminalText(record.value), wt.warning, "'", suffix});
		return message;
	}

	/** @brief Render capacity details with the existing alignment and palette. */
	std::string formatUsbCapacity(const WriteTheme& wt, const UsbValidationRecord& record) {
		std::string message;
		appendText(message, {wt.failure, "ISO exceeds target device capacity:\n"});
		auto sizeLabel = [&](std::string_view label, std::string_view size) {
			appendText(message, {wt.failure, label, wt.size, size, " ", wt.editorReset,
				UI::Palette::DimGray, "("});
		};
		sizeLabel("    ISO    = ", formatFileSize(record.isoSize));
		appendText(message, {wt.file, terminalText(record.isoFilename), UI::Palette::DimGray, ")\n"});
		sizeLabel("    Device = ", formatFileSize(record.deviceSize));
		appendText(message, {wt.warning, terminalText(record.value), wt.success, " <", terminalText(record.driveName), ">",
			UI::Palette::DimGray, ")", wt.editorReset});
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
			appendText(message, {wt.failure, "Root privileges are required", wt.editorReset});
			return message;
		case UsbValidationError::IdentityChanged: return "Device validation failed";
		case UsbValidationError::MappingsChanged: return "Device mappings changed; select the devices again";
		case UsbValidationError::NotRemovable: suffix = " is not a removable USB block device"; break;
		case UsbValidationError::Draining: suffix = " is still draining a cancelled write"; break;
		case UsbValidationError::Mounted: suffix = " or its partitions are mounted"; break;
		case UsbValidationError::Busy: suffix = " has pending kernel-level tasks"; break;
		case UsbValidationError::SizeUnavailable:
			appendText(message, {wt.failure, "Failed to get size for ", wt.warning, "'", terminalText(record.value), "'", wt.editorReset});
			return message;
		case UsbValidationError::CapacityExceeded: return formatUsbCapacity(wt, record);
		default: return formatUsbMappingError(wt, record);
	}
	appendText(message, {wt.warning, "'", terminalText(record.value), "'", wt.editorReset, wt.failure, suffix, wt.editorReset});
	return message;
}

namespace UsbDiagnosticPresentation {
	std::string plainErr(const WriteTheme& wt, const std::string& msg) {
		std::string result;
		appendText(result, {wt.failure, msg, wt.editorReset});
		return result;
	}

	std::string pathErr(const WriteTheme& wt, const std::string& path, const std::string& msg) {
		std::string s;
		appendText(s, {wt.warning, "'", terminalText(path), "'", wt.editorReset, wt.failure, msg, wt.editorReset});
		return s;
	}

	void printValidationErrors(const WriteTheme& wt, const std::vector<std::string>& errs) {
		std::cerr << "\n" << wt.failure << "Validation errors:" << wt.editorReset << wt.reset << "\n";
		const bool nonInteractive = GlobalState::isNonInteractive.load();
		for (const auto& e : errs) {
			std::cerr << " \u2022 ";
			// Insert punctuation before the trailing palette reset, not after it.
			std::string_view message = e;
			if (nonInteractive && message.find('\n') == std::string_view::npos &&
				message.ends_with(wt.editorReset)) {
				message.remove_suffix(wt.editorReset.size());
				std::cerr << message;
				if (!message.empty() && message.back() != '.') {
					std::cerr << '.';
				}
				std::cerr << wt.editorReset;
			} else {
				std::cerr << e;
			}
			std::cerr << wt.reset << "\n";
		}
		std::cerr << wt.editorReset << (nonInteractive ? "\n" : "");
	}
} // namespace UsbDiagnosticPresentation
