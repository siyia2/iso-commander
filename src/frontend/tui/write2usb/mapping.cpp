// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mapping.cpp
 * @brief Interactive image-to-device mapping and USB write confirmation.
 */

module isocmd.frontend.tui.write2usb.mapping;

import std;
import isocmd.frontend.util.display.diagnostics;
import isocmd.frontend.tui.info.help;
import isocmd.frontend.util.output.verbose;
import isocmd.backend.platform.posix;
import isocmd.frontend.util.editor.lineEditor;
import isocmd.backend.infra.cancellation;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.util.editor.bindings.hotkeys;
import isocmd.frontend.util.editor.bindings.completion;
import isocmd.backend.threadpool.threadpool;
import isocmd.backend.config.display;
import isocmd.frontend.util.prompts.pause;
import isocmd.frontend.util.prompts.resize;
import isocmd.frontend.util.terminal.syncOutput;
import isocmd.frontend.util.terminal.size;
import isocmd.frontend.util.display.themes;
import isocmd.backend.text.strings;
import isocmd.backend.infra.scopeGuards;
import isocmd.frontend.tui.write2usb.guards;
import isocmd.frontend.util.terminal.textWidth;
import isocmd.backend.write2usb.device.discovery;
import isocmd.frontend.tui.write2usb.monitor;
import isocmd.backend.write2usb.device.pairValidation;
import isocmd.frontend.util.write2usb.truncate;
import isocmd.backend.units.size;
import isocmd.frontend.util.write2usb.screen;
import isocmd.backend.write2usb.state.task;

namespace fs = std::filesystem;

/**
 * namespace MappingPrompt  (interactive prompt and confirmation UI)
 */

namespace MappingPrompt {
	/**
	 * @brief Represents summary information for a physical removable storage device.
	 */
	struct DeviceInfo {
		/**
		 * @brief Device node path (e.g., /dev/sdb).
		 */
		std::string path;

		/**
		 * @brief Total storage capacity in bytes.
		 */
		std::uint64_t size;

		/**
		 * @brief Vendor or model drive name.
		 */
		std::string driveName;

		/**
		 * @brief Human-readable formatted file size string.
		 */
		std::string sizeStr;

		/**
		 * @brief True if an error occurred while probing the device.
		 */
		bool error;
	};

	/**
	 * @brief Represents a single row in the pre-burn warning confirmation table.
	 */
	struct WarnRow {
		/**
		 * @brief Target device path.
		 */
		std::string device;

		/**
		 * @brief Drive model/name description.
		 */
		std::string driveName;

		/**
		 * @brief Formatted storage device size.
		 */
		std::string deviceSizeStr;

		/**
		 * @brief Source ISO filename.
		 */
		const IsoInfo& iso;
	};

	/**
	 * @brief Constructs the interactive index prompt string for device mapping input.
	 *
	 * @param wt The active write theme configuration.
	 * @return std::string Formatted ANSI-colored prompt string.
	 */
	std::string buildIdxPrompt(const WriteTheme& wt) {
		std::string prompt("\n");
		appendText(prompt, {UI::Palette::PromptIndexGreen, "IDX>DEVICE", wt.editorPrimaryCol, " ↵ for ",
							UI::Palette::PromptYellow, "write2usb", wt.editorPrimaryCol,
							", ? for help: ", wt.editorResetCol});
		return prompt;
	}

	/**
	 * @brief Reject a batch that exceeds the effective worker limit.
	 *
	 * @param limit Effective thread pool size.
	 * @param jobCount Minimum jobs before mapping or actual jobs after validation.
	 * @param wt The active write theme configuration.
	 * @return true If the selection limit has been exceeded.
	 * @return false If within safe execution limits.
	 */
	bool checkWriteJobsExceedThreadPool(std::size_t limit, std::size_t jobCount, const WriteTheme& wt) {
		if (jobCount <= limit) {
			return false;
		}
		auto render = [&] {
			SyncOutput sync;
			clearScrollBuffer();
			std::cout << "\n"
			          << wt.colorFailure << "Error: "
			          << UI::Palette::Yellow << "write2usb"
			          << wt.colorFailure << " selection limit" << wt.colorFailure << " is "
			          << wt.colorWarning << limit
			          << wt.colorFailure << " (thread pool size)."
			          << wt.speedCol << "\n";
		};
		pressEnterToTryWithRepaint(render);
		return true;
	}

	/**
	 * @brief Collects probe information and sizes for a list of USB device paths.
	 *
	 * @param usbDevices Vector of detected USB device node paths.
	 * @return std::vector<DeviceInfo> Sorted and populated device details.
	 */
	std::vector<DeviceInfo> collectAndSortDeviceInfos(const std::vector<std::string>& usbDevices) {
		std::vector<DeviceInfo> deviceInfos;
		deviceInfos.reserve(usbDevices.size());
		for (const auto& device : usbDevices) {
			try {
				std::string driveName = getDriveName(device);
				std::uint64_t deviceSize = getBlockDeviceSize(device);
				std::string sizeStr = formatFileSize(deviceSize);
				deviceInfos.push_back({device, deviceSize, std::move(driveName), std::move(sizeStr), false});
			} catch (...) {
				deviceInfos.push_back({device, 0, "", "", true});
			}
		}

		std::sort(deviceInfos.begin(), deviceInfos.end(), [](const DeviceInfo& a, const DeviceInfo& b) {
			if (a.error != b.error) {
				return !a.error;
			}
			return a.size > b.size;
		});
		return deviceInfos;
	}

	/**
	 * @brief Shorten the directory first and reserve space for the ISO size.
	 */
	std::string selectedIsoRow(const IsoInfo& iso, std::size_t index, std::size_t usableCols, const WriteTheme& wt) {
		const auto label = terminalText(iso.path);
		const auto [dir, name] = extractDirectoryAndFilename(label, "write2usb");
		std::string row;
		appendText(row, {wt.indexCol, " ", std::to_string(index), "> "});
		const auto fixed = visibleWidth(row) + utf8Cols(iso.sizeStr) + 3; // " (size)"
		if (!displayConfig::toggleNamesOnly) {
			if (auto shown = fitListDirectory(dir, fixed + utf8Cols(name), usableCols)) {
				row += wt.pathCol;
				if (shown->size() < dir.size()) {
					row += "…";
				}
				appendText(row, {*shown, "/"});
			}
		}
		const auto nameStart = row.size();
		appendText(row, {wt.fileCol, name});
		if (usableCols > fixed + 1) {
			fitRowToWidth(row, nameStart, usableCols - fixed);
		}
		appendText(row, {" ", UI::Palette::DimGray, "(", wt.sizeCol, iso.sizeStr, UI::Palette::DimGray, ")"});
		if (usableCols && usableCols <= fixed + 1) {
			fitRowToWidth(row, 0, usableCols);
		}
		return row;
	}

	/**
	 * @brief Render the current device snapshot at the requested width.
	 * The mapping idle hook updates the snapshot and completion paths together.
	 * Mounted and busy labels are queried afresh on each render.
	 */
	struct DevicePrompt {
		const std::vector<IsoInfo>& sortedIsos;
		std::vector<DeviceInfo> deviceInfos;
		const WriteTheme& wt;

		/**
		 * @brief Render selected images, devices and the mapping prompt.
		 */
		std::string render(std::size_t cols) const;
	};

	/** @brief Fit the selected images and removable devices to the current terminal width. */
	std::string DevicePrompt::render(std::size_t cols) const {
		const auto usableCols = cols > 1 ? cols - 1 : 0;
		std::string text;
		appendText(text, {"\n", color, "Selected ", wt.fileCol, "ISO", color, ":\n\n"});

		for (std::size_t i = 0; i < sortedIsos.size(); ++i) {
			appendText(text, {selectedIsoRow(sortedIsos[i], i + 1, usableCols, wt), "\n"});
		}

		appendText(text, {"\n", color, "Removable USB Block Devices:", wt.editorResetCol, "\n\n"});
		if (deviceInfos.empty()) {
			appendText(text, {" ", wt.colorFailure, "No devices detected!", wt.editorResetCol, "\n"});
		} else {
			// One mount table snapshot for all rows of this render.
			const DeviceDiscoveryPaths paths{};
			const auto mountSources = readMountSources(paths);
			for (const auto& dev : deviceInfos) {
				if (dev.error) {
					appendText(text, {" ", wt.colorFailure, terminalText(dev.path), " (error)", wt.editorResetCol, "\n"});
				} else {
					appendText(text, {wt.deviceCol, " ", terminalText(dev.path), wt.infoLabel, " <", terminalText(dev.driveName),
						"> ", UI::Palette::DimGray, "(", wt.sizeCol, dev.sizeStr, UI::Palette::DimGray, ")"});
					const auto status = WriteValidation::deviceStatusLabel(dev.path, paths, mountSources);
					if (!status.empty()) {
						appendText(text, {wt.colorFailure, " ", status, wt.editorResetCol});
					}
					text += '\n';
				}
			}
		}
		text += buildIdxPrompt(wt);
		return text;
	}

	/**
	 * @brief Generates warning row dataset structures from validated ISO-to-device mapping pairs.
	 *
	 * @param validPairs Vector of validated ISO and target device mappings.
	 * @return std::vector<WarnRow> Compact structural rows ready for confirmation formatting.
	 */
	std::vector<WarnRow> buildWarnRows(const std::vector<std::pair<IsoInfo, std::string>>& validPairs) {
		std::vector<WarnRow> warnRows;
		warnRows.reserve(validPairs.size());
		for (const auto& [iso, device] : validPairs) {
			warnRows.push_back({device, getDriveName(device), formatFileSize(getBlockDeviceSize(device)), iso});
		}
		return warnRows;
	}

	/**
	 * @brief Renders the destructive action confirmation table layout for terminal UI.
	 *
	 * @param cols Current terminal column width constraint.
	 * @param clearFirst If true, issues screen reset sequence codes before painting.
	 * @param devicePrompt Device list and ISO selection to redraw.
	 * @param mainInputString User-supplied input string to echo back.
	 * @param warnRows Structural warning metadata row items.
	 * @param wt The active write theme configuration.
	 * @return std::vector<size_t> Calculated character widths per rendered line for window resizing hooks.
	 */
	std::vector<std::size_t> renderConfirmRows(
		std::size_t cols,
		bool clearFirst,
		const MappingPrompt::DevicePrompt& devicePrompt,
		const std::string& mainInputString,
		const std::vector<WarnRow>& warnRows,
		const WriteTheme& wt
	) {
		const std::size_t usableCols = cols > 1 ? cols - 1 : 1;
		std::vector<std::size_t> widths;

		if (clearFirst) {
			std::cout << "\033[H\033[2J\033[3J";
			std::cout << promptHeaderForRepaint(devicePrompt.render(cols));
			std::cout << buildIdxPrompt(wt) << terminalText(mainInputString) << "\n";
			std::cout << "\n";
		} else {
			std::cout << "\n";
			widths.push_back(0);
		}

		std::cout << wt.colorWarning << "WARNING: This will "
		          << UI::Palette::Red << "*ERASE ALL DATA*"
		          << wt.colorWarning << " on:" << wt.editorResetCol << "\n\n";
		widths.push_back(0);
		widths.push_back(utf8Cols("WARNING: This will *ERASE ALL DATA* on:"));
		widths.push_back(0);
		editorBindKeySequence("?", editorInsertKey);
		for (const auto& r : warnRows) {
			const std::size_t fixedWidth = 17 + r.device.size() + utf8Cols(r.driveName)
									+ utf8Cols(r.deviceSizeStr) + utf8Cols(r.iso.sizeStr);
			const std::size_t availForName = usableCols > fixedWidth ? usableCols - fixedWidth : 0;
			const std::string shownName = truncateIsoName(terminalText(r.iso.filename), availForName);

			std::string row;
			appendText(row, {UI::Palette::DimGray, " {", wt.deviceCol, terminalText(r.device),
				" ", wt.infoLabel, "<", terminalText(r.driveName), ">", UI::Palette::DimGray, " (",
				wt.sizeCol, r.deviceSizeStr, UI::Palette::DimGray, ")} ", color, "←",
				UI::Palette::DimGray, " {", wt.fileCol, shownName, UI::Palette::DimGray, " (",
				wt.sizeCol, r.iso.sizeStr, UI::Palette::DimGray, ")}"});

			const std::string clipped = clipToWidth(row, usableCols);
			std::cout << clipped << "\n";
			widths.push_back(std::min(visibleWidth(clipped), usableCols));
		}

		std::cout << "\n";
		widths.push_back(0);
		return widths;
	}

	/**
	 * @brief Confirms valid ISO-to-device mappings.
	 *
	 * @param devicePrompt Device list and mapping prompt to redraw.
	 * @param mainInputString The raw input string entered by the user.
	 * @param warnRows        Warning rows generated for the valid pairs.
	 * @param wt              The current write theme configuration.
	 * @return true when confirmed; false when declined or aborted.
	 */
	bool confirmDeviceMappings(
		const MappingPrompt::DevicePrompt& devicePrompt,
		const std::string& mainInputString,
		const std::vector<WarnRow>& warnRows,
		const WriteTheme& wt) {
		const std::size_t drawnCols = terminalSize().cols;
		SyncOutput promptFrame;
		auto drawnWidths = renderConfirmRows(drawnCols, true, devicePrompt, mainInputString, warnRows, wt);
		std::string confirmPrompt("\001");
		appendText(confirmPrompt, {color, "\002", "Proceed? (y/n): ", wt.editorResetCol});

		ConfirmationModeGuard confirmGuard;
		auto repaint = [&](std::size_t cols) {
			return renderConfirmRows(cols, true, devicePrompt, mainInputString, warnRows, wt);
		};
		auto ans = readWriteConfirmation(confirmPrompt, repaint, drawnCols, std::move(drawnWidths))
			.value_or(std::string{});
		while (!ans.empty() && std::isspace(static_cast<unsigned char>(ans.back()))) {
			ans.pop_back();
		}

		return ans == "y" || ans == "Y";
	}
} // namespace MappingPrompt

/**
 * Device mapping collection (public API)
 */

namespace {
	/**
	 * @brief Prompts the user to acknowledge parse or validation errors with window-resize
	 * repaint support.
	 *
	 * Disables `SIGINT` and `Ctrl+D` before waiting for acknowledgement when validation fails.
	 *
	 * @param devicePrompt Device list and ISO selection to redraw.
	 * @param rawInput Raw user input string to re-display alongside the error message.
	 * @param messages List of parse or validation error messages to render.
	 * @param wt Active write theme configuration.
	 * @param pauseForContinue True to wait to continue (e.g., missing root permissions); false to retry.
	 * @param ignoreSignals True to ignore `SIGINT` and disable `Ctrl+D` prior to prompting.
	 */
	void handlePromptErrors(
		const MappingPrompt::DevicePrompt& devicePrompt,
		const std::string& rawInput,
		const std::vector<std::string>& messages,
		const WriteTheme& wt,
		bool pauseForContinue,
		bool ignoreSignals) {
		if (ignoreSignals) {
			std::signal(posix::kSIGINT, posix::ignoreSignal());
			disable_ctrl_d();
		}

		const auto renderError = [&] {
			SyncOutput sync;
			clearScrollBuffer();
			std::cout << promptHeaderForRepaint(devicePrompt.render(terminalSize().cols));
			std::cout << MappingPrompt::buildIdxPrompt(wt) << terminalText(rawInput) << "\n";
			std::cerr << "\n" << wt.editorErrorCol << "Errors:" << wt.editorResetCol << "\n";
			std::ranges::for_each(messages, [](const auto& error) {
				std::cerr << color << " • " << error << "\n";
			});
		};

		const auto pause = pauseForContinue ? pressEnterToContinueWithRepaint : pressEnterToTryWithRepaint;
		pause(renderError);
	}


	/** @brief Render structured validation errors before displaying the prompt. */
	std::vector<std::string> renderValidationErrors(const std::vector<UsbValidationRecord>& records) {
		std::vector<std::string> messages;
		messages.reserve(records.size());
		for (const auto& record : records) {
			messages.push_back(formatUsbValidationDiagnostic(record));
		}
		return messages;
	}

	/** @brief Read a mapping while refreshing the displayed device snapshot on the UI thread. */
	std::optional<std::string> readDeviceMapping(
		MappingPrompt::DevicePrompt& devicePrompt, std::vector<std::string>& usbDevices,
		std::vector<DeviceIdentity>& deviceIdentities, WriteMapping::Discover discover,
		std::optional<SyncOutput>& promptFrame, WriteDeviceMonitor::Monitor& monitor) {
		auto frame = devicePrompt.render(terminalSize().cols);
		const auto repaintDevices = [&] {
			SyncOutput sync;
			frame = devicePrompt.render(terminalSize().cols);
			clearScrollBuffer();
			std::cout << promptHeaderForRepaint(frame);
		};

		// Keep notification handling and repainting on the editor thread.
		using WriteDeviceMonitor::RefreshSchedule;
		RefreshSchedule schedule(std::chrono::steady_clock::now(), monitor.active());
		std::function<void()> refresh = [&] {
			const auto now = std::chrono::steady_clock::now();
			const auto changes = monitor.changes();
			const auto action = schedule.tick(now, changes, monitor.active(), !usbDevices.empty());
			if (action == RefreshSchedule::Action::None) {
				return;
			}
			if (action == RefreshSchedule::Action::Discover) {
				auto devices = discover();
				auto identities = captureDeviceIdentities(devices);
				if (!std::is_permutation(identities.begin(), identities.end(),
					deviceIdentities.begin(), deviceIdentities.end())) {
					devicePrompt.deviceInfos = MappingPrompt::collectAndSortDeviceInfos(devices);
					usbDevices = std::move(devices);
					deviceIdentities = std::move(identities);
				}
			}
			auto updated = devicePrompt.render(terminalSize().cols);
			if (updated == frame) {
				return;
			}
			frame = std::move(updated);
			SyncOutput sync;
			clearScrollBuffer();
			std::cout << promptHeaderForRepaint(frame) << '\n' << std::flush;
			redisplayPrompt();
		};

		promptFrame.emplace();
		editorStartupHook = nullptr;
		armPendingInputRestore();
		auto deviceInput = [&] {
			static std::function<void()>* activeRefresh = nullptr;
			ScopedOverride callback(activeRefresh, &refresh);
			ScopedOverride hook(editorEventHook, +[]() -> int { (*activeRefresh)(); return 0; });
			return editLineWithResize(frame, repaintDevices);
		}();
		editorStartupHook = nullptr;
		return deviceInput;
	}

	/** @brief Compare confirmed targets against their displayed identity and metadata snapshot. */
	std::vector<std::pair<std::string, std::uint64_t>> validateConfirmedIdentities(
		const std::vector<std::pair<IsoInfo, std::string>>& validPairs,
		const std::vector<DeviceIdentity>& deviceIdentities,
		const MappingPrompt::DevicePrompt& devicePrompt, WriteMapping::Discover discover,
		std::vector<UsbValidationRecord>& validationErrors) {
		// Compare only confirmed targets against the selection snapshot; unrelated
		// hotplug events must not invalidate an otherwise unchanged mapping.
		const auto currentDevices = discover();
		const auto currentIdentities = captureDeviceIdentities(currentDevices);
		std::vector<std::pair<std::string, std::uint64_t>> sizes;
		sizes.reserve(validPairs.size());
		for (const auto& [iso, device] : validPairs) {
			const auto previous = std::ranges::find(deviceIdentities, device, &DeviceIdentity::first);
			const auto current = std::ranges::find(currentIdentities, device, &DeviceIdentity::first);
			const auto info = std::ranges::find(devicePrompt.deviceInfos, device, &MappingPrompt::DeviceInfo::path);
			const auto size = getBlockDeviceSize(device);
			sizes.emplace_back(device, size);
			if (previous == deviceIdentities.end() || current == currentIdentities.end() ||
				*previous != *current || info == devicePrompt.deviceInfos.end() || info->error ||
				info->size != size || info->driveName != getDriveName(device)) {
				validationErrors.push_back({UsbValidationError::IdentityChanged, {}, {}, {}, 0, 0});
				return {};
			}
		}
		return sizes;
	}

	/** @brief Repeat mapping validation and reject a changed mapping count. */
	std::vector<std::pair<IsoInfo, std::string>> revalidateConfirmedMappings(
		const std::vector<std::pair<std::size_t, std::string>>& deviceMap,
		const std::vector<IsoInfo>& sortedIsos, WriteMapping::Validate validate,
		bool noPermissions, std::size_t expectedCount, std::vector<UsbValidationRecord>& validationErrors,
		WriteMapping::ValidateConfirmed validateConfirmed, const std::vector<std::pair<std::string, std::uint64_t>>& sizes) {
		if (!validationErrors.empty()) {
			return {};
		}
		auto checkedPairs = validateConfirmed
			? validateConfirmed(deviceMap, sortedIsos, noPermissions, validationErrors, sizes)
			: validate(deviceMap, sortedIsos, noPermissions, validationErrors);
		if (!validationErrors.empty()) {
			return {};
		}
		if (checkedPairs.size() != expectedCount) {
			validationErrors.push_back({UsbValidationError::MappingsChanged, {}, {}, {}, 0, 0});
			return {};
		}
		return checkedPairs;
	}

	/** @brief Bind each accepted mapping to the target metadata seen at confirmation. */
	bool attachTargets(std::vector<std::pair<IsoInfo, std::string>>& pairs,
		const std::vector<DeviceIdentity>& identities, const std::vector<std::pair<std::string, std::uint64_t>>& sizes) {
		for (auto& [iso, device] : pairs) {
			const auto id = std::ranges::find(identities, device, &DeviceIdentity::first);
			if (id == identities.end()) {
				return false;
			}
			const auto size = std::ranges::find(sizes, device, &std::pair<std::string, std::uint64_t>::first);
			if (size == sizes.end()) {
				return false;
			}
			iso.target = {id->second, size->second};
		}
		return true;
	}
} // namespace

/**
 * @brief Interactive loop to collect, parse, validate, and confirm mappings between ISO images
 * and USB storage targets.
 *
 * Manages the interactive terminal session using the native line editor, displaying available ISOs and USB devices,
 * parsing user mapping inputs, validating device permissions and constraints, displaying warnings, and prompting
 * for final user confirmation. After confirmation, compares selected targets against their
 * recorded generation (when available), capacity and model, then repeats mapping validation.
 * Any failure rejects the entire batch and returns to selection; unrelated device changes
 * do not invalidate confirmed targets. Capacity is checked before dispatch. The writer
 * rechecks the confirmed capacity and any recorded generation on the opened device.
 *
 * @param discover Callback that supplies the available USB devices.
 * @param noPermissions Whether the caller lacks authorization to write the devices.
 * @param validate Callback that checks the requested mappings and collects diagnostics.
 * @param selectedIsos Vector of selected ISO files designated for writing.
 * @return std::vector<std::pair<IsoInfo, std::string>> Vector of confirmed (ISO, Target Device) association pairs,
 *         or an empty vector if cancelled or stopped by thread pool limits.
 */
std::vector<std::pair<IsoInfo, std::string>> WriteMapping::collectWithDevices(
	const std::vector<IsoInfo>& selectedIsos, Discover discover, Validate validate, bool noPermissions,
	ValidateConfirmed validateConfirmed) {
	PendingLineEditorTextClearGuard pendingTextGuard;
	const WriteTheme wt = getWriteTheme();
	auto& pendingInput = RetainAndRestoreLineEditorBuffer::g_editorPendingText;
	RetainAndRestoreLineEditorBuffer::clearPendingInput();

	// Only the devices can change while the user refreshes or corrects a mapping.
	std::vector<IsoInfo> sortedIsos;
	while (true) {
		TerminalStateGuard termGuard;
		// Every selected ISO requires at least one target.
		const auto limit = getStaticThreadPool().threadCount();
		if (MappingPrompt::checkWriteJobsExceedThreadPool(limit, selectedIsos.size(), wt)) {
			return {};
		}

		displayErrors();

		if (sortedIsos.empty()) {
			sortedIsos = selectedIsos;
			std::sort(sortedIsos.begin(), sortedIsos.end(), [](const IsoInfo& a, const IsoInfo& b) {
				return a.size > b.size;
			});
		}

		WriteDeviceMonitor::Monitor monitor(discover == static_cast<Discover>(getRemovableUsbDevices));
		auto usbDevices = discover();
		auto deviceIdentities = captureDeviceIdentities(usbDevices);
		MappingPrompt::DevicePrompt devicePrompt{
			sortedIsos, MappingPrompt::collectAndSortDeviceInfos(usbDevices), wt};

		g_completerData = {&sortedIsos, &usbDevices};
		reset_custom_keybindingsForCpMvWrite2Usb();

		std::optional<SyncOutput> promptFrame;
		auto deviceInput = readDeviceMapping(devicePrompt, usbDevices, deviceIdentities, discover, promptFrame, monitor);
		if (!deviceInput) {
			return {};
		}

		auto& mainInputString = *deviceInput;
		if (mainInputString.empty()) {
			continue;
		}
		if (mainInputString == "\x1b") {
			return {};
		}
		if (mainInputString == "?") {
			helpMappings();
			continue;
		}

		editorAddHistory(*deviceInput);

		std::vector<UsbValidationRecord> parseErrors;
		auto deviceMap = parseDeviceMappings(mainInputString, sortedIsos.size(), parseErrors);
		if (!parseErrors.empty()) {
			handlePromptErrors(devicePrompt, mainInputString, renderValidationErrors(parseErrors), wt, false, false);
			continue;
		}

		std::vector<UsbValidationRecord> validationErrors;
		auto validPairs = validate(deviceMap, sortedIsos, noPermissions, validationErrors);
		if (!validationErrors.empty()) {
			handlePromptErrors(devicePrompt, mainInputString, renderValidationErrors(validationErrors), wt, noPermissions, true);
			continue;
		}

		// One ISO can map to several devices. Keep an oversized mapping editable.
		if (validPairs.empty() || MappingPrompt::checkWriteJobsExceedThreadPool(limit, validPairs.size(), wt)) {
			pendingInput = std::move(mainInputString);
			continue;
		}

		auto warnRows = MappingPrompt::buildWarnRows(validPairs);
		if (MappingPrompt::confirmDeviceMappings(devicePrompt, mainInputString, warnRows, wt)) {
			const auto sizes = validateConfirmedIdentities(validPairs, deviceIdentities, devicePrompt, discover, validationErrors);
			auto checkedPairs = revalidateConfirmedMappings(deviceMap, sortedIsos, validate,
				noPermissions, validPairs.size(), validationErrors, validateConfirmed, sizes);
			if (validationErrors.empty()) {
				if (!attachTargets(checkedPairs, deviceIdentities, sizes)) {
					return {};
				}
				setupSignalHandlerCancellations();
				GlobalState::g_operationCancelled.store(false);
				return checkedPairs;
			}
			handlePromptErrors(devicePrompt, mainInputString, renderValidationErrors(validationErrors), wt, false, true);
			RetainAndRestoreLineEditorBuffer::clearPendingInput();
			continue;
		}

		editorBindKeySequence("?", help_handler);
		pendingInput = std::move(mainInputString);
	}
}

/**
 * @brief Prompt for source-to-device assignments and return confirmed, revalidated pairs.
 *
 * Failed post-confirmation validation returns to selection without dispatching any target.
 */
std::vector<std::pair<IsoInfo, std::string>> collectDeviceMappings(
	const std::vector<IsoInfo>& selectedIsos) {
	return WriteMapping::collectWithDevices(selectedIsos, getRemovableUsbDevices, validateDevices,
		posix::geteuid() != 0, validateConfirmedDevices);
}
