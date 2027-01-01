// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file files.cpp
 * @brief Format transfer, removal and conversion outcomes.
 */

module isocmd.frontend.util.display.diagnostics;

import std;
import isocmd.backend.ops.shared.diagnostics;
import isocmd.frontend.util.display.themes;
import isocmd.frontend.util.display.sourcePath;
import isocmd.backend.text.strings;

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
		const auto vt = getTheme();
		const auto label = vt.label;
		std::string msg;
		appendText(msg, {vt.failure, "✗ ", vt.warning});
		if (r.error == Error::SameFile) {
			appendText(msg, {terminalText(directory), "/", terminalText(r.sourceFile)});
		} else {
			msg.append(source);
		}
		if (r.error == Error::SourceCollision || r.error == Error::Exists) {
			appendText(msg, {label, " → ", vt.warning, terminalText(r.destinationDir), terminalText(r.sourceFile)});
		}
		appendText(msg, {label, ": ", r.error == Error::MissingFile ? vt.missing : vt.failure,
			errorToken(r.error), vt.reset});
		return msg;
	}

	/** @brief Preserve the distinct retained-source failure palette. */
	std::string formatRetainedSource(std::string_view source) {
		const auto c = getTheme();
		std::string msg;
		appendText(msg, {c.failure, "✗ ", c.warning, source, c.label, ": ", c.failure,
			"RemoveSrcFailed", c.reset});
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
	const auto colors = getTheme();
	const bool success = r.outcome == Outcome::Completed;
	std::string msg;
	msg.reserve(160 + source.size() + r.destinationDir.size() + r.destinationFile.size());
	if (success) {
		appendText(msg, {colors.success, "✓ ", source});
	} else {
		appendText(msg, {colors.failure, "✗ ", colors.warning, source});
	}
	if (r.kind == Kind::Transfer) {
		appendText(msg, {colors.label, " → ", success ? colors.accent : colors.warning,
			terminalText(r.destinationDir), terminalText(r.destinationFile)});
	}
	if (!success) {
		appendText(msg, {colors.label, ": ", r.error == Error::MissingFile ?
			colors.missing : colors.failure, errorToken(r.error)});
	} else if (r.kind == Kind::Removal) {
		appendText(msg, {colors.label, ": Deleted"});
	}
	msg.append(UI::Palette::BoldReset);
	return msg;
}

std::string formatConversionDiagnostic(const diagnostics::ConversionRecord& r) {
	using diagnostics::ConversionOutcome;
	const auto themes = getTheme();
	std::string msg;
	if (r.outcome == ConversionOutcome::Completed) {
		appendText(msg, {themes.success, "✓ ", themes.success, terminalText(r.path), themes.label, ": ", r.sourceType, " → ISO"});
	} else {
		const auto [dir, name] = extractDirectoryAndFilename(r.path, "conversions");
		const auto path = buildDisplaySrc(dir, name);
		if (r.outcome == ConversionOutcome::Skipped) {
			appendText(msg, {themes.warning, "– ", themes.success, path, themes.label, ": ", themes.warning, "ISOalrExists"});
		} else {
			appendText(msg, {themes.failure, "✗ ", themes.warning, path, themes.label, ": ",
				r.error == Error::MissingFile ? themes.missing : themes.failure, errorToken(r.error)});
		}
	}
	msg.append(UI::Palette::BoldReset);
	return msg;
}
