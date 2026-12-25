// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file diagnostics.cpp
 * @brief Render transfer and mount diagnostics with existing theme and path conventions.
 */

module isocmd.frontend.util.display.diagnostics;

import std;
import isocmd.backend.config.settings;
import isocmd.backend.app.execMode;
import isocmd.backend.write2usb.device.pairValidation;
import isocmd.backend.units.size;
import isocmd.backend.ops.mounts.paths;
import isocmd.backend.ops.shared.results;
import isocmd.backend.config.display;
import isocmd.backend.ops.shared.diagnostics;
import isocmd.frontend.util.display.themes;
import isocmd.frontend.util.display.sourcePath;
import isocmd.backend.text.manipulation;
import isocmd.backend.text.sort;

namespace {
	/**
	 * @brief Case-insensitive three-way compare, with equal case variants resolved by the caller.
	 */
	inline int compareIgnoreCase(std::string_view a, std::string_view b) {
		const std::size_t n = std::min(a.size(), b.size());
		for (std::size_t i = 0; i < n; ++i) {
			const int x = std::tolower(static_cast<unsigned char>(a[i]));
			const int y = std::tolower(static_cast<unsigned char>(b[i]));
			if (x != y) {
				return x < y ? -1 : 1;
			}
		}
		if (a.size() == b.size()) {
			return 0;
		}
		return a.size() < b.size() ? -1 : 1;
	}

	/**
	 * @brief Sort compact references, materializing full lines only for ties and output.
	 */
	template <class Record, class Select, class Key, class Format, class Compare = decltype(&compareIgnoreCase)>
	void emitSorted(const std::vector<Record>& records, Select select, Key key, Format format,
		const std::function<void(std::string_view)>& emit, Compare compare = compareIgnoreCase) {
		// Sort by a derived key while borrowing the original record.
		struct Ref {
			std::invoke_result_t<Key, const Record&> key;
			const Record* record;
		};

		std::vector<Ref> refs;
		refs.reserve(std::count_if(records.begin(), records.end(), select));
		for (const auto& r : records) {
			if (select(r)) {
				refs.push_back({key(r), &r});
			}
		}

		std::sort(refs.begin(), refs.end(), [&](const Ref& a, const Ref& b) {
			if (int c = compare(a.key, b.key)) {
				return c < 0;
			}
			if (a.record == b.record) {
				return false;
			}
			const auto left = format(*a.record);
			const auto right = format(*b.record);
			if (int c = compareIgnoreCase(left, right)) {
				return c < 0;
			}
			return left < right;
		});
		std::optional<std::string> previous;
		for (const auto& ref : refs) {
			auto line = format(*ref.record);
			if (previous && line == *previous) {
				continue;
			}
			emit(line);
			previous = std::move(line);
		}
	}
} // namespace


namespace {
	using diagnostics::Error;
	using diagnostics::Kind;
	using diagnostics::Outcome;
	using diagnostics::TransferRecord;

	/** @brief Map semantic errors to existing user-visible tokens. */
	std::string_view errorToken(Error error) {
		switch (error) {
			case Error::None: return {};
			case Error::SameFile: return "SameFile";
			case Error::SourceCollision: return "SelectedSource";
			case Error::MissingFile: return "MissingFile";
			case Error::Exists: return "ISOalrExists (use -o)";
			case Error::RemoveSource: return "RemoveSrcFailed";
			case Error::Cancelled: return "Cancelled";
			case Error::NoAccess: return "NoAccess";
			case Error::NoSpace: return "NoSpace";
			case Error::Failed: return "Failed";
		}
		return "Failed";
	}

	/** @brief Preserve the validation-specific palette and full-path SameFile exception. */
	std::string formatValidation(const TransferRecord& r, std::string_view source, std::string_view directory) {
		const auto vt = getVerboseTheme();
		const auto label = resolveVerboseTheme().label;
		std::string msg;
		appendText(msg, {vt.red, "✗ ", vt.yellow});
		if (r.error == Error::SameFile) {
			appendText(msg, {directory, "/", r.sourceFile});
		} else {
			msg.append(source);
		}
		if (r.error == Error::SourceCollision || r.error == Error::Exists) {
			appendText(msg, {label, " → ", vt.yellow, r.destinationDir, r.sourceFile});
		}
		appendText(msg, {label, ": ", r.error == Error::MissingFile ? vt.purple : vt.red,
			errorToken(r.error), vt.reset});
		return msg;
	}

	/** @brief Preserve the distinct retained-source failure palette. */
	std::string formatRetainedSource(std::string_view source) {
		const auto* theme = getActiveTheme();
		const bool original = globalTheme == "original";
		const auto label = original ? UI::Palette::Red : theme->secondary;
		const auto path = original ? UI::Palette::Yellow : theme->warning;
		std::string msg;
		appendText(msg, {label, "✗ ", path, source, resolveVerboseTheme().label, ": ", label,
			"RemoveSrcFailed", UI::Palette::BoldReset});
		return msg;
	}
} // namespace

/** @brief Render a transfer or removal result without modifying the record. */
std::string formatTransferDiagnostic(const diagnostics::TransferRecord& r) {
	std::string path;
	std::string_view directory = r.sourceDir;
	if (!directory.empty()) {
		path = r.sourceDir + "/" + r.sourceFile;
		directory = extractDirectoryAndFilename(path, "cp_mv_rm").first;
	}
	const auto source = buildDisplaySrc(directory, r.sourceFile);
	if (r.kind == Kind::Validation) {
		return formatValidation(r, source, directory);
	}
	if (r.kind == Kind::RetainedSource) {
		return formatRetainedSource(source);
	}
	const auto colors = getCpMvRmColors();
	const bool success = r.outcome == Outcome::Completed;
	std::string msg;
	msg.reserve(160 + source.size() + r.destinationDir.size() + r.destinationFile.size());
	if (success) {
		appendText(msg, {colors.success_path, "✓ ", source});
	} else {
		appendText(msg, {colors.error_label, "✗ ", colors.error_path, source});
	}
	if (r.kind == Kind::Transfer) {
		appendText(msg, {colors.success_label, " → ", success ? colors.dest_path : colors.error_path,
			r.destinationDir, r.destinationFile});
	}
	if (!success) {
		appendText(msg, {colors.success_label, ": ", r.error == Error::MissingFile ?
			getConversionThemeStrings().missingLabel : colors.error_label, errorToken(r.error)});
	} else if (r.kind == Kind::Removal) {
		appendText(msg, {colors.success_label, ": Deleted"});
	}
	msg.append(UI::Palette::BoldReset);
	return msg;
}

/**
 * Mount results: records are turned into lines only when printed.
 */
namespace {
	/**
	 * @brief Displayed image path used for case-insensitive result ordering.
	 */
	std::string displayedPathKey(const std::string& isoPath) {
		auto [dir, file] = extractDirectoryAndFilename(isoPath, "mount");
		return buildDisplaySrc(dir, file);
	}

	/**
	 * @brief Builds the printed line for one record (formatted only when displayed).
	 */
	std::string formatMountLine(const SemanticUIColors& tc, const MountRecord& r) {
		std::string line;
		line.reserve(512);
		const auto path = displayedPathKey(r.isoPath);
		std::string_view code = r.code ? r.code : "";

		if (r.kind == MountRecKind::Failed) {
			appendText(line, {tc.error, "✗ ", tc.warning, path});
		} else {
			const auto mountPoint = buildMountPoint(r.isoPath);
			const auto [dir, name] = extractDirectoryAndFilename(mountPoint, "mount");
			if (r.kind == MountRecKind::Skipped) {
				appendText(line, {tc.warning, "– ", tc.path});
				code = "alrMounted";
			} else {
				appendText(line, {tc.path, "✓ "});
			}
			appendText(line, {path, tc.label, " → ", tc.highlight, dir, "/", name});
		}

		if (!code.empty() || r.kind == MountRecKind::Failed) {
			appendText(line, {tc.label, " {", code, "}"});
		}
		line.append(tc.reset);
		return line;
	}
} // namespace

/**
 * @brief Emit sorted, deduplicated mount messages for the requested result category.
 */
void forEachMountLine(MountRecKind kind, const std::function<void(std::string_view)>& fn) {
	const auto tc = resolveVerboseTheme();
	const auto& records = verboseResults.view().mountRecords;
	if (kind == MountRecKind::ContextFailed) {
		return;
	}
	if (kind == MountRecKind::Failed && std::any_of(records.begin(), records.end(), [](const MountRecord& r) {
		return r.kind == MountRecKind::ContextFailed;
	})) {
		std::string line;
		appendText(line, {tc.error, "✗ Failed to create mount context", tc.reset});
		fn(line);
	}
	emitSorted(
		records, [kind](const MountRecord& r) { return r.kind == kind; },
		[](const MountRecord& r) { return displayedPathKey(r.isoPath); },
		[&](const MountRecord& r) { return formatMountLine(tc, r); }, fn);
}

namespace {
	/**
	 * @brief Formatter for unmount-specific verbose terminal messages.
	 * @details Generates ANSI color-coded strings for unmounting operations,
	 * utilizing std::string_view and buffer reservation to ensure high performance
	 * and minimal heap allocations during batch processing.
	 */
	struct VerboseMessageFormatter {
		const SemanticUIColors tc;

		/**
		 * @brief Resolve the colors used to format unmount results.
		 */
		VerboseMessageFormatter() : tc(resolveVerboseTheme()) {}

		/**
		 * Change parameters to std::string_view to avoid caller-side allocations
		 */
		/**
		 * @brief Build the unmount result line for the supplied path and status.
		 */
		std::string format(std::string_view messageType, std::string_view path) const {
			std::string buf;
			// Pre-calculating a safe minimum size prevents multiple reallocations during append
			buf.reserve(128 + path.size());

			auto appendError = [&](std::string_view tag) {
				appendText(buf, {tc.error, "✗ ", tc.warning, path, tc.label, " {", tag, "}", tc.reset});
			};

			// Compare mount paths without allocating strings.
			if (messageType == "success") {
				appendText(buf, {tc.path, "✓ ", path, tc.reset});
			} else if (messageType == "root_error") {
				appendError("needsRoot");
			} else if (messageType == "error") {
				appendError("notAnISO");
			} else if (messageType == "cancel") {
				appendError("cxl");
			}

			return buf;
		}
	};
} // namespace

/**
 * @brief Formats a mount point path for console output.
 * @details Breaks the path into segments using parseMountPointComponents.
 * Converts non-owning string_views into a styled, owning std::string based
 * on ANSI palette settings and user display configuration.
 *
 * @param isoDir The directory path to format.
 * @return A fully constructed, styled string ready for display.
 */
static std::string formatDirText(const std::string& isoDir) {
	auto dirParts = parseMountPointComponents(isoDir);

	std::string formattedDir{std::get<1>(dirParts)};
	std::string_view squareColor = UI::Palette::DimGray;

	if (displayConfig::toggleFullListUmount) {
		formattedDir = std::string(std::get<0>(dirParts))
		               + formattedDir
		               + std::string(squareColor)
		               + std::string(std::get<2>(dirParts))
		               + std::string(UI::Palette::BoldReset);
	}

	return formattedDir;
}

/**
 * @brief Formats a mount-point path with the selected verbose message template.
 *
 * @param isoDir Directory path to display.
 * @param fmt Verbose message formatter.
 * @param messageKey Key of the message template.
 * @return Styled verbose message.
 */
static std::string formatDirForDisplay(const std::string& isoDir, VerboseMessageFormatter& fmt, const char* messageKey) {
	return fmt.format(messageKey, formatDirText(isoDir));
}

/**
 * @brief Emit sorted unmount messages for the selected outcome.
 */
void forEachUmountLine(bool completed, const std::function<void(std::string_view)>& fn) {
	VerboseMessageFormatter formatter;
	emitSorted(
		verboseResults.view().umountRecords, [completed](const UmountRecord& r) { return r.completed == completed; },
		[](const UmountRecord& r) { return formatDirText(r.mountPoint); },
		[&](const UmountRecord& r) { return formatDirForDisplay(r.mountPoint, formatter, r.messageKey); },
		fn);
}

/** @brief Preserve the conversion-specific palette, tokens and output path convention. */
std::string formatConversionDiagnostic(const diagnostics::ConversionRecord& r) {
	using diagnostics::ConversionOutcome;
	const auto themes = getConversionThemeStrings();
	std::string msg;
	if (r.outcome == ConversionOutcome::Completed) {
		appendText(msg, {themes.okPath, "✓ ", themes.okPath, r.path, themes.okLabel, ": ", r.sourceType, " → ISO"});
	} else {
		const auto [dir, name] = extractDirectoryAndFilename(r.path, "conversions");
		const auto path = buildDisplaySrc(dir, name);
		if (r.outcome == ConversionOutcome::Skipped) {
			appendText(msg, {themes.skipLabel, "– ", themes.skipPath, path, themes.okLabel, ": ", themes.skipLabel, "ISOalrExists"});
		} else {
			appendText(msg, {themes.errLabel, "✗ ", themes.errPath, path, themes.okLabel, ": ",
				r.error == Error::MissingFile ? themes.missingLabel : themes.errLabel, errorToken(r.error)});
		}
	}
	msg.append(UI::Palette::BoldReset);
	return msg;
}

namespace {
	/** @brief Select the existing messages for one group, including standalone input errors. */
	const std::unordered_set<std::string>& messagesFor(std::optional<MountRecKind> kind) {
		const auto& results = verboseResults.view();
		if (!kind) {
			return results.uniqueErrorTokenMessages;
		}
		if (*kind == MountRecKind::Completed) {
			return results.operationCompleted;
		}
		return *kind == MountRecKind::Skipped ? results.operationSkipped : results.operationFailed;
	}

	/** @brief Emit legacy messages deterministically, including paths differing only in case. */
	void emitMessages(const std::unordered_set<std::string>& messages,
		const std::function<void(std::string_view)>& emit) {
		std::vector<std::string_view> views(messages.begin(), messages.end());
		std::sort(views.begin(), views.end(), [](auto a, auto b) {
			const auto order = compareIgnoreCase(a, b);
			return order ? order < 0 : a < b;
		});
		for (auto message : views) {
			emit(message);
		}
	}
} // namespace

/** @brief Borrow filenames for natural ordering. Only ties and emitted rows need full formatting. */
void forEachResultLine(std::optional<MountRecKind> kind, const std::function<void(std::string_view)>& emit) {
	using namespace diagnostics;
	if (kind == MountRecKind::ContextFailed) {
		return;
	}
	const auto& messages = messagesFor(kind);
	emitMessages(messages, emit);
	if (!kind) {
		return;
	}
	const auto& results = verboseResults.view();
	auto distinct = [&](std::string_view line) {
		if (messages.empty() || !messages.contains(std::string(line))) {
			emit(line);
		}
	};
	if (*kind != MountRecKind::Skipped) {
		const auto outcome = *kind == MountRecKind::Completed ? Outcome::Completed : Outcome::Failed;
		emitSorted(results.transferRecords, [outcome](const TransferRecord& r) { return r.outcome == outcome; },
			[](const TransferRecord& r) { return std::string_view(r.sourceFile); },
			formatTransferDiagnostic, distinct, naturalCompare);
	}
	const auto outcome = *kind == MountRecKind::Completed ? ConversionOutcome::Completed :
		*kind == MountRecKind::Skipped ? ConversionOutcome::Skipped : ConversionOutcome::Failed;
	emitSorted(results.conversionRecords, [outcome](const ConversionRecord& r) { return r.outcome == outcome; },
		[](const ConversionRecord& r) { return std::string_view(r.path).substr(r.path.rfind('/') + 1); },
		formatConversionDiagnostic, distinct, naturalCompare);
}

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
		appendText(message, {wt.warnLabel, label, "'", wt.errLabel, record.value, wt.warnLabel, "'", suffix});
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
		appendText(message, {wt.fileCol, record.isoFilename, UI::Palette::DimGray, ")\n"});
		sizeLabel("    Device = ", formatFileSize(record.deviceSize));
		appendText(message, {wt.warnLabel, record.value, wt.infoLabel, " <", record.driveName, ">",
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
			appendText(message, {wt.errLabel, "Failed to get size for ", wt.errPath, "'", record.value, "'", wt.editorResetCol});
			return message;
		case UsbValidationError::CapacityExceeded: return formatUsbCapacity(wt, record);
		default: return formatUsbMappingError(wt, record);
	}
	appendText(message, {wt.errPath, "'", record.value, "'", wt.editorResetCol, wt.errLabel, suffix, wt.editorResetCol});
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
} // namespace UsbDiagnosticPresentation

/** @brief Render a configuration persistence diagnostic. */
std::string formatConfigDiagnostic(const ConfigDiagnostic& record) {
	auto [label, accent, warning, error, reset, path, highlight, data, str] = resolveOptionsTheme();
	std::string message;
	switch (record.error) {
		case ConfigError::AccessFailed:
			appendText(message, {"\n", error, "Error: Unable to access configuration file: ",
				warning, "'", record.path, "'", error, ".\033[J\n", reset});
			break;
	}
	return message;
}
