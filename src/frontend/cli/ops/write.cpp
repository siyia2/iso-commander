// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file write.cpp
 * @brief Command-line USB write requests and argument validation.
 */

module isocmd.frontend.cli.automation;

import std;
import isocmd.frontend.util.display.diagnostics;
import isocmd.backend.text.strings;
import isocmd.backend.platform.posix;
import isocmd.backend.threadpool.threadpool;
import isocmd.frontend.util.display.themes;
import isocmd.backend.write2usb.state.draining;
import isocmd.backend.write2usb.device.pairValidation;
import isocmd.backend.write2usb.device.discovery;
import isocmd.backend.write2usb.iso.writer;
import isocmd.frontend.util.write2usb.dispatch;
import isocmd.backend.write2usb.state.task;

namespace fs = std::filesystem;

/**
 * Write-to-USB branch (w2usb)
 */

/**
 * @brief Validates root privileges and partitions command-line arguments into ISOs and devices.
 *
 * Checks that the current process has root privileges (`geteuid() == 0`) and separates
 * input paths starting with `/dev/` into device arguments and all other paths into ISO arguments.
 * Validates that at least one ISO and one target device are specified, and enforces
 * that either a single ISO is used for all devices or counts match one-to-one.
 *
 * @param args Parsed command-line arguments containing paths and execution flags.
 * @param wt The active write theme configuration for styling error messages.
 * @param[out] isoArgs Output vector populated with extracted ISO file paths.
 * @param[out] devArgs Output vector populated with extracted target device paths.
 * @return true if all prerequisite and argument count checks pass; false otherwise.
 */
static bool validatePrerequisitesAndArgs(const ParsedArgs& args, const WriteTheme& wt,
	std::vector<std::string>& isoArgs,
	std::vector<std::string>& devArgs) {
	using namespace WriteValidation;

	if (posix::geteuid() != 0) {
		IsoCli::errMsg("Root privileges required for writing ISOs to USB devices.");
		return false;
	}

	for (const auto& a : args.paths) {
		(a.rfind("/dev/", 0) == 0 ? devArgs : isoArgs).push_back(a);
	}

	if (isoArgs.empty()) {
		UsbDiagnosticPresentation::printValidationErrors(wt, {UsbDiagnosticPresentation::plainErr(wt, "No ISO files specified")});
		return false;
	}
	if (devArgs.empty()) {
		UsbDiagnosticPresentation::printValidationErrors(wt, {UsbDiagnosticPresentation::plainErr(wt, "No target devices specified")});
		return false;
	}
	if (isoArgs.size() != 1 && isoArgs.size() != devArgs.size()) {
		std::string message;
		appendText(message, {"ISO count: ", std::to_string(isoArgs.size()), ", device count: ",
			std::to_string(devArgs.size()),
			"; use one ISO for all devices or one device per ISO"});
		UsbDiagnosticPresentation::printValidationErrors(wt, {UsbDiagnosticPresentation::plainErr(wt, message)});
		return false;
	}
	return true;
}

/**
 * @brief Validates a collection of ISO file paths and populates their metadata.
 *
 * Iterates through raw ISO path arguments, verifying that each entry points to a
 * regular file without a final symlink and with a `.iso` extension, is non-empty, and is readable.
 * Successfully validated files are converted into structured `IsoInfo` objects.
 *
 * @param isoArgs Vector of raw ISO file path strings from command-line arguments.
 * @param wt The active write theme configuration for styling error messages.
 * @param[out] errors Collection accumulating formatted validation error strings.
 * @return std::vector<IsoInfo> A vector containing metadata for all successfully validated ISOs.
 */
static std::vector<IsoInfo> validateIsos(const std::vector<std::string>& isoArgs,
	const WriteTheme& wt,
	std::vector<std::string>& errors) {
	using namespace WriteValidation;

	std::vector<IsoInfo> isos;
	for (const auto& raw : isoArgs) {
		std::error_code ec;
		fs::path p(raw);
		if (!fs::is_regular_file(fs::symlink_status(p, ec))) {
			errors.push_back(UsbDiagnosticPresentation::pathErr(wt, raw, " is not a regular file"));
			continue;
		}
		std::string ext = p.extension().string();
		std::transform(ext.begin(), ext.end(), ext.begin(), static_cast<int (*)(int)>(std::tolower));
		if (ext != ".iso") {
			errors.push_back(UsbDiagnosticPresentation::pathErr(wt, raw, " is not an ISO file"));
			continue;
		}
		const auto size = fs::file_size(p, ec);
		if (ec || size == 0) {
			errors.push_back(UsbDiagnosticPresentation::pathErr(wt, raw, " is empty or unreadable"));
			continue;
		}
		const fs::path canon = fs::canonical(p, ec);
		const std::string full = ec ? p.string() : canon.string();
		isos.push_back(makeIsoInfo(full, fs::path(full), size));
	}
	return isos;
}

/** @brief Carry the validated capacity and identity through to the writer. */
struct ValidatedWriteTarget {
	std::uint64_t capacity;
	TargetSnapshot identity;
};

/**
 * @brief Validates target storage devices for write operations.
 *
 * Resolves canonical device paths, checks for duplicate device entries in the argument list,
 * and delegates device-specific checks via
 * @c WriteValidation::checkDevice.
 *
 * @param devArgs Vector of raw target device path strings.
 * @param wt The active write theme configuration for styling error messages.
 * @param[out] errors Collection accumulating formatted validation error strings.
 * @param[out] devices Output vector populated with validated canonical device paths.
 * @param[out] targets Validated capacities and available disk generations.
 */
static void validateDevices(const std::vector<std::string>& devArgs,
	const WriteTheme& wt,
	std::vector<std::string>& errors,
	std::vector<std::string>& devices,
	std::vector<ValidatedWriteTarget>& targets) {
	using namespace WriteValidation;
	std::unordered_set<std::string> seen;
	for (const auto& raw : devArgs) {
		std::error_code ec;
		const fs::path canon = fs::canonical(raw, ec);
		const std::string dev = ec ? raw : canon.string();

		if (!seen.insert(dev).second) {
			errors.push_back(UsbDiagnosticPresentation::pathErr(wt, raw, " is listed more than once"));
			continue;
		}
		const auto sequence = captureDeviceIdentities({dev}).front().second;
		std::uint64_t size = 0;
		if (auto err = checkDevice(dev, raw, size)) {
			errors.push_back(formatUsbValidationDiagnostic(*err));
			continue;
		}
		devices.push_back(dev);
		targets.push_back({size, {sequence, size}});
	}
}

/**
 * @brief Verifies that requested write jobs fit within the thread pool capacity.
 *
 * Prints the formatted `write2usb` selection limit error to `std::cerr` if
 * `jobCount` exceeds `pool.threadCount()`.
 *
 * @param wt Active `write2usb` UI theme used for diagnostic formatting.
 * @param jobCount Number of write pairs to execute concurrently.
 * @param pool Worker thread pool whose capacity limits parallel jobs.
 * @return bool `true` if `jobCount` is within `pool.threadCount()`; `false` otherwise.
 */
static bool checkWriteJobsFitThreadPool(const WriteTheme& wt,
	std::size_t jobCount,
	const ThreadPool& pool) {
	if (jobCount <= pool.threadCount()) {
		return true;
	}

	std::cerr << "\n" << wt.colorFailure << "Error: "
	          << UI::Palette::Yellow << "write2usb"
	          << wt.colorFailure << " selection limit is "
	          << wt.colorWarning << pool.threadCount()
	          << wt.colorFailure << " (current active threads)."
	          << wt.editorResetCol << "\n\n";
	return false;
}

/**
 * @brief Non-interactive ISO -> USB writer orchestration function.
 *
 * Arguments starting with `/dev/` are treated as target devices; all others are treated as ISOs.
 * A single ISO can be written to multiple devices, or ISO and device counts must match
 * and are paired in argument order.
 *
 * Every validation error is collected and reported (using the write2usb UI theme) before
 * any hardware is touched. Per device, this includes checks in @c WriteValidation::checkDevice
 * and capacity checks in @c WriteValidation::checkCapacity.
 *
 * @param args Parsed command-line arguments containing target devices, ISO paths, and execution flags.
 * @return int Returns `0` if all write operations completed successfully; `1` on validation failure,
 *             write failure, thread pool capacity overflow, or user cancellation.
 */
int handleWriteUsb(const ParsedArgs& args) {
	using namespace WriteValidation;
	const WriteTheme wt = getWriteTheme();

	std::vector<std::string> isoArgs, devArgs;
	if (!validatePrerequisitesAndArgs(args, wt, isoArgs, devArgs)) {
		return 1;
	}

	std::vector<std::string> errors;
	std::vector<IsoInfo> isos = validateIsos(isoArgs, wt, errors);

	std::vector<std::string> devices;
	std::vector<ValidatedWriteTarget> targets;
	validateDevices(devArgs, wt, errors, devices, targets);

	std::vector<std::pair<IsoInfo, std::string>> pairs;
	if (errors.empty()) {
		pairs.reserve(devices.size());
		for (std::size_t d = 0; d < devices.size(); ++d) {
			const auto& iso = isos.size() == 1 ? isos.front() : isos[d];
			if (auto error = checkCapacity(iso, devices[d], targets[d].capacity)) {
				errors.push_back(formatUsbValidationDiagnostic(*error));
			} else {
				pairs.emplace_back(iso, devices[d]).first.target = targets[d].identity;
			}
		}
	}

	if (!errors.empty()) {
		// Deduplicate diagnostics only; repeated ISO arguments and duplicate
		// target validation must retain their original mapping semantics.
		std::unordered_set<std::string> seenErrors;
		std::erase_if(errors, [&seenErrors](const auto& error) {
			return !seenErrors.insert(error).second;
		});
		UsbDiagnosticPresentation::printValidationErrors(wt, errors);
		return 1;
	}

	if (!checkWriteJobsFitThreadPool(wt, pairs.size(), getStaticThreadPool())) {
		return 1;
	}
	bool succeeded = false;
	if (args.silentMode) {
		succeeded = WriteExecution::performSilent(pairs, writeIsoToDevice, args.verifyUsb);
	} else {
		performWriteOperation(pairs, &succeeded, args.verifyUsb);
	}
	g_drainingManager.joinAll();
	if (!args.silentMode) {
		std::cout << "\n";
	}
	return succeeded ? 0 : 1;
}
