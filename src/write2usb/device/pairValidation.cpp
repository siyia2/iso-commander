// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file pairValidation.cpp
 * @brief Eligibility checks for ISO images and destination devices.
 */

// Validates USB targets and ISO-to-device mappings before any destructive operation.

module isocmd.write2usb.device.pairValidation;

import std;
import isocmd.write2usb.state.task;
import isocmd.util.stringManipulation;
import isocmd.app.execMode;
import isocmd.ui.display.themes;
import isocmd.write2usb.device.discovery;
import isocmd.util.units.sizeFormatting;
import isocmd.write2usb.state.task;
import isocmd.write2usb.state.draining;

namespace fs = std::filesystem;

// --------------------------------------------------------------------------- //
// namespace WriteValidation                                                   //
// --------------------------------------------------------------------------- //

namespace WriteValidation {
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
		appendText(s, {wt.errPath, "'", path, "'", wt.editorResetCol, wt.errLabel, msg, wt.editorResetCol});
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

	/**
	 * @brief Reports whether a block device still has write I/O in flight.
	 *
	 * Reads the read/write request counters in
	 * /sys/block/DEVICE/inflight. This also detects writes still being flushed
	 * by another process. Returns false if the counters cannot be read.
	 *
	 * @param device Whole-disk path (e.g. "/dev/sdb").
	 * @param paths Filesystem roots for the in-flight counters.
	 * @return true if one or more write requests are still pending.
	 */
	bool isDeviceBusy(const std::string& device, const DeviceDiscoveryPaths& paths) {
		const std::string name = std::filesystem::path(device).filename().string();
		std::ifstream in(paths.sysBlock / name / "inflight");
		unsigned long reads = 0, writes = 0;
		if (!(in >> reads >> writes)) {
			return false;
		}
		return writes > 0;
	}

	/**
	 * @brief Return the mounted or busy indicator for a candidate device.
	 */
	std::string_view deviceStatusLabel(const std::string& device, const DeviceDiscoveryPaths& paths) {
		return deviceStatusLabel(device, paths, readMountSources(paths));
	}

	/** @brief Same indicator, judged against a caller-supplied mount snapshot. */
	std::string_view deviceStatusLabel(const std::string& device, const DeviceDiscoveryPaths& paths,
		const std::vector<std::string>& mountSources) {
		if (isDeviceMounted(device, paths, mountSources)) {
			return "[MOUNTED]";
		}
		if (g_drainingManager.isDeviceDraining(device) || isDeviceBusy(device, paths)) {
			return "[BUSY]";
		}
		return {};
	}

	/**
	 * @brief Runs the device-level checks, independent of the paired ISO.
	 *
	 * Checks, in order:
	 * -# The device is a removable USB block device (isRemovableUsbDevice).
	 * -# The device is not reserved by the drain manager, which tracks writes still
	 *    being drained by this process after cancellation.
	 * -# The device and its partitions are not mounted (isDeviceMounted).
	 * -# The device has no write I/O in flight (interactive and non-interactive modes)
	 *    (@c isDeviceBusy). This also catches pending writes from another
	 *    process, which the in-process set cannot track.
	 * -# The device size can be determined (getBlockDeviceSize).
	 *
	 * - @p wt     Active write theme.
	 * - @p device Path used for the checks (canonical /dev/sdX).
	 * - @p shown  Path displayed in error messages (what the user typed).
	 * - @p size Device size in bytes; only valid when no error is returned.
	 * - @p paths Filesystem roots for device discovery and validation.
	 * @return An error message for the first failed check, or std::nullopt if the
	 *         device is ready for writing.
	 */
	static std::optional<std::string> checkDeviceWithSnapshot(const WriteTheme& wt, const std::string& device,
		const std::string& shown, std::uint64_t& size,
		const DeviceDiscoveryPaths& paths, const std::vector<std::string>* mounts,
		std::optional<std::uint64_t> confirmedSize) {
		if (!isRemovableUsbDevice(device, paths)) {
			return pathErr(wt, shown, " is not a removable USB block device");
		}

		if (g_drainingManager.isDeviceDraining(device)) {
			return pathErr(wt, shown, " is still draining a cancelled write");
		}

		if (mounts ? isDeviceMounted(device, paths, *mounts) : isDeviceMounted(device, paths)) {
			return pathErr(wt, shown, " or its partitions are mounted");
		}

		if (isDeviceBusy(device, paths)) {
			return pathErr(wt, shown, " has pending kernel-level tasks");
		}

		size = confirmedSize ? *confirmedSize : getBlockDeviceSize(device, paths);
		if (size == 0) {
			std::string e;
			appendText(
				e, {wt.errLabel, "Failed to get size for ", wt.errPath, "'", shown, "'", wt.editorResetCol});
			return e;
		}
		return std::nullopt;
	}

	/** @brief Validate a device using live metadata and mount information. */
	std::optional<std::string> checkDevice(const WriteTheme& wt, const std::string& device,
		const std::string& shown, std::uint64_t& size, const DeviceDiscoveryPaths& paths) {
		return checkDeviceWithSnapshot(wt, device, shown, size, paths, nullptr, std::nullopt);
	}

	/**
	 * @brief Checks that an ISO fits on a device.
	 *
	 * - @p wt         Active write theme.
	 * - @p iso        ISO to be written.
	 * - @p device     Device path, used for the message and to look up the
	 *                   drive name.
	 * - @p deviceSize Device capacity in bytes (as returned by checkDevice).
	 * @return A themed validation error with aligned size details (filename,
	 *         device path, drive name), or std::nullopt if the ISO fits.
	 */
	std::optional<std::string> checkCapacity(const WriteTheme& wt, const IsoInfo& iso,
		const std::string& device, std::uint64_t deviceSize) {
		if (iso.size <= deviceSize) {
			return std::nullopt;
		}

		std::string e;
		appendText(e, {wt.errLabel, "ISO exceeds target device capacity:\n"});
		auto sizeLabel = [&](std::string_view label, std::string_view size) {
			appendText(e, {wt.errLabel, label, wt.sizeCol, size, " ", wt.editorResetCol,
				UI::Palette::DimGray, "("});
		};
		sizeLabel("    ISO    = ", iso.sizeStr);
		appendText(e, {wt.fileCol, iso.filename, UI::Palette::DimGray, ")\n"});
		sizeLabel("    Device = ", formatFileSize(deviceSize));
		appendText(e, {wt.warnLabel, device, wt.infoLabel, " <", getDriveName(device), ">",
			UI::Palette::DimGray, ")", wt.editorResetCol});
		return e;
	}
} // namespace WriteValidation

// --------------------------------------------------------------------------- //
// Validation and mapping parser (public API)                                  //
// --------------------------------------------------------------------------- //

/**
 * @brief Validates a set of ISO-to-device mappings and returns only the
 * viable pairs.
 *
 * If @p noPermissions is true, validation is skipped and a
 * "Root privileges are required" error is reported. Otherwise each pair is
 * checked with WriteValidation::checkDevice and then
 * WriteValidation::checkCapacity.
 *
 * Live validation collects errors into @p validationErrors and returns passing
 * pairs; confirmed validation stops at the first error and returns an empty
 * vector. Callers must reject batches with errors. Reporting the errors
 * (printing, prompting, signal handling) is the caller's job.
 *
 * @param deviceMap        Pairs of (1-based ISO index, device path) to validate.
 * @param selectedIsos     Ordered ISOs corresponding to the indices.
 * @param noPermissions    True if the process lacks root; validation is
 *                         skipped and a privilege error is reported.
 * @param validationErrors Receives all live validation errors or the first confirmed validation error.
 * @param confirmedSizes   Freshly confirmed device capacities, or nullptr for live validation.
 * @return Passing (IsoInfo, device) pairs in live mode; an empty vector on
 *         any failure in confirmed mode or when permissions are lacking.
 */
static std::vector<std::pair<IsoInfo, std::string>> validateDeviceBatch(
	const std::vector<std::pair<std::size_t, std::string>>& deviceMap,
	const std::vector<IsoInfo>& selectedIsos,
	bool noPermissions,
	std::vector<std::string>& validationErrors,
	const std::vector<std::pair<std::string, std::uint64_t>>* confirmedSizes) {
	using namespace WriteValidation;
	const WriteTheme wt = getWriteTheme();

	std::vector<std::pair<IsoInfo, std::string>> validPairs;

	if (noPermissions) {
		validationErrors.push_back(plainErr(wt, "Root privileges are required"));
		return {};
	}

	if (confirmedSizes && confirmedSizes->size() != deviceMap.size()) {
		validationErrors.emplace_back("Device mappings changed; select the devices again");
		return {};
	}
	const auto mounts = confirmedSizes ? readMountSources() : std::vector<std::string>{};
	for (const auto& [index, device] : deviceMap) {
		const auto& iso = selectedIsos[index - 1];

		std::uint64_t deviceSize = 0;
		std::optional<std::uint64_t> size;
		if (confirmedSizes) {
			const auto found = std::ranges::find(*confirmedSizes, device,
				&std::pair<std::string, std::uint64_t>::first);
			if (found == confirmedSizes->end()) {
				validationErrors.emplace_back("Device mappings changed; select the devices again");
				return {};
			}
			size = found->second;
		}
		if (auto err = checkDeviceWithSnapshot(wt, device, device, deviceSize, {},
			confirmedSizes ? &mounts : nullptr, size)) {
			validationErrors.push_back(std::move(*err));
			if (confirmedSizes) {
				return {};
			}
			continue;
		}
		if (auto err = checkCapacity(wt, iso, device, deviceSize)) {
			validationErrors.push_back(std::move(*err));
			if (confirmedSizes) {
				return {};
			}
			continue;
		}
		validPairs.emplace_back(iso, device);
	}

	return validPairs;
}

/** @brief Validate mappings using live per-device checks. */
std::vector<std::pair<IsoInfo, std::string>> validateDevices(
	const std::vector<std::pair<std::size_t, std::string>>& deviceMap,
	const std::vector<IsoInfo>& selectedIsos, bool noPermissions,
	std::vector<std::string>& validationErrors) {
	return validateDeviceBatch(deviceMap, selectedIsos, noPermissions, validationErrors, nullptr);
}

/** @brief Reuse fresh confirmed capacities and one mount snapshot; stop at the first failure. */
std::vector<std::pair<IsoInfo, std::string>> validateConfirmedDevices(
	const std::vector<std::pair<std::size_t, std::string>>& deviceMap,
	const std::vector<IsoInfo>& selectedIsos, bool noPermissions,
	std::vector<std::string>& validationErrors, const std::vector<std::pair<std::string, std::uint64_t>>& confirmedSizes) {
	return validateDeviceBatch(deviceMap, selectedIsos, noPermissions, validationErrors, &confirmedSizes);
}

/**
 * @brief Parses a semicolon-delimited mapping string into (index, device) pairs.
 *
 * Expected format: "1>/dev/sdb;2>/dev/sdc", where each token is
 * INDEX>DEVICE_PATH. Whitespace around the index and the device path is
 * ignored (e.g. "1 > /dev/sdb"). Enforced:
 *  - Valid INDEX>DEVICE format per token.
 *  - Decimal digits only, with an index within [1, isoCount].
 *  - Device path starts with /dev/ and exists.
 *  - No device used more than once, compared after symlink resolution (e.g.
 *    /dev/sdb and its /dev/disk/by-id/usb-... alias count as the same device).
 *  - Every selected ISO index has at least one mapping.
 *
 * @par Symlink resolution
 * Each device path is resolved with std::filesystem::canonical(), so the
 * returned paths are always the real device nodes (e.g. /dev/sdb), never the
 * alias the user typed. Callers must use the returned path for every later
 * check and for the write itself. Messages that show a device afterwards
 * therefore display the resolved path.
 *
 * Errors are appended to @p errors; the caller inspects this vector to
 * decide whether to re-prompt. Error messages for a rejected token show the
 * path as the user typed it, except for the duplicate-device error, which
 * shows the resolved path.
 *
 * This parser checks path existence and mapping uniqueness only. It does
 * not verify that a device is removable, unmounted, or large enough; those
 * checks are performed later by validateDevices().
 *
 * @param pairString   Raw input containing semicolon-separated mappings.
 * @param isoCount Number of selected images, used to bound valid indices.
 * @param[out] errors  Cleared, then populated with human-readable error
 *                     messages.
 * @return Vector of valid (1-based index, canonical device path) pairs.
 */
std::vector<std::pair<std::size_t, std::string>> parseDeviceMappings(const std::string& pairString,
	std::size_t isoCount, std::vector<std::string>& errors) {
	std::vector<std::pair<std::size_t, std::string>> deviceMap;
	std::unordered_set<std::string> usedDevices;
	std::vector<bool> mapped(isoCount);
	const auto wt = getWriteTheme();
	errors.clear();

	auto error = [&](std::string_view label, std::string_view value, std::string_view suffix = "") {
		auto& message = errors.emplace_back();
		appendText(message, {wt.warnLabel, label, "'", wt.errLabel, value, wt.warnLabel, "'", suffix});
	};

	auto parse = [&](std::string_view pair) {
		const auto sep = pair.find('>');
		if (sep == pair.npos) {
			return error("Invalid pair format: ", pair);
		}
		const auto indexStr = trimMappingPart(pair.substr(0, sep));
		if (indexStr.empty()) {
			return error("Invalid index: ", indexStr);
		}

		std::size_t index = 0;
		const auto [end, status] = std::from_chars(indexStr.data(), indexStr.data() + indexStr.size(), index);
		if (status != std::errc{} || end != indexStr.data() + indexStr.size()) {
			return error("Invalid index: ", indexStr);
		}
		if (!index || index > isoCount) {
			return error("Invalid index ", indexStr);
		}

		const auto device = trimMappingPart(pair.substr(sep + 1));
		if (!device.starts_with("/dev/")) {
			return error("Invalid device path: ", device);
		}

		std::error_code ec;
		auto path = fs::canonical(device, ec).string();
		if (ec) {
			return error("Device not found: ", device);
		}
		if (!usedDevices.insert(path).second) {
			return error("Device ", path, " used multiple times");
		}
		deviceMap.emplace_back(index, std::move(path));
		mapped[index - 1] = true;
	};

	std::string_view remaining(pairString), part;
	while (nextSemicolonPath(remaining, part)) {
		auto pair = trimMappingPart(part);
		if (!pair.empty()) {
			parse(pair);
		}
	}
	for (std::size_t i = 0; i < isoCount; ++i)
		if (!mapped[i]) {
			error("Missing mapping for ISO ", std::to_string(i + 1));
		}

	return deviceMap;
}
