// SPDX-License-Identifier: GPL-3.0-or-later

/** @file import.cpp
 * @brief Import explicit ISO files and grouped directory searches.
 */

module isocmd.frontend.cli.automation;

import std;
import isocmd.frontend.util.display.themes;
import isocmd.backend.database.storage;
import isocmd.backend.infra.cancellation;
import isocmd.backend.search.isoTraversal;
import isocmd.backend.search.reporting;
import isocmd.backend.text.sort;
import isocmd.backend.text.strings;

namespace fs = std::filesystem;

using namespace IsoCli;

namespace {
	/** @brief Keep explicit files and directory results in the same import batch. */
	struct ImportBatch {
		std::vector<std::string> roots;
		std::vector<std::string> files;
		bool hasErrors = false;

		/** @brief Resolve relative operands without losing explicit symlink paths. */
		void addOperand(const std::string& raw, bool silent) {
			try {
				const auto status = fs::status(raw);
				if (!fs::exists(status)) {
					warnMsg(silent, "does not exist, skipping.", raw);
				} else if (!fs::is_regular_file(status) && !fs::is_directory(status)) {
					warnMsg(silent, "is not a valid file or directory, skipping.", raw);
				} else if (fs::is_regular_file(status) && !matchesExtension(filenameExtension(raw), ".iso")) {
					warnMsg(silent, "is not an ISO file, skipping.", raw);
				} else if (auto path = normalizeIsoSearchPath(fs::absolute(raw).native())) {
					auto& destination = fs::is_directory(status) ? roots : files;
					destination.push_back(std::move(*path));
					return;
				} else {
					warnMsg(silent, "could not be resolved, skipping.", raw);
				}
			} catch (const fs::filesystem_error& e) {
				warnFilesystemError(silent, "Error processing path: ", e, raw);
			}
			hasErrors = true;
		}

		/** @brief Validate each operand once and retain each normalized root once. */
		void collect(const ParsedArgs& args) {
			std::unordered_set<std::string_view> seen;
			for (const auto& raw : args.paths) {
				if (GlobalState::g_operationCancelled.load()) {
					return;
				}
				if (seen.insert(raw).second) {
					addOperand(raw, args.silentMode);
				}
			}
		}

		/** @brief Use the same parallel ISO discovery as the interactive command. */
		void scan(const ParsedArgs& args) {
			scanRoots(args, roots, hasErrors, [&](const SearchCallbacks& callbacks) {
				std::atomic<std::size_t> total{0};
				discoverIsoPaths(roots, files, total, callbacks, args.maxDepth);
			});
		}

		/** @brief Count distinct paths and exclude names that cannot fit a single database row. */
		void prepareRows(bool silent) {
			sortStringsLexically(files);
			files.erase(std::unique(files.begin(), files.end()), files.end());
			std::erase_if(files, [&](const std::string& path) {
				if (!path.contains('\n') && !path.ends_with('\r')) {
					return false;
				}
				warnMsg(silent, "cannot be stored in the ISO database, skipping.", path);
				hasErrors = true;
				return true;
			});
		}
	};
} // namespace

/** @brief Merge valid discoveries once, reporting partial scan failures to scripts. */
int handleImport(const ParsedArgs& args) {
	if (args.paths.empty()) {
		errMsg("import requires at least one path.");
		return 1;
	}

	ImportBatch batch;
	const auto& cancelled = GlobalState::g_operationCancelled;
	batch.collect(args);
	batch.scan(args);
	if (!cancelled.load()) {
		batch.prepareRows(args.silentMode);
	}
	const auto saved = cancelled.load() ? DatabaseSaveResult{} : saveToDatabase(batch.files, &cancelled);
	if (saved.status != DatabaseSaveStatus::Updated && cancelled.load()) {
		verboseWarn(args.silentMode, "ImportISO cancelled by user.");
		return 1;
	}
	if (saved.status == DatabaseSaveStatus::Failed) {
		errMsg("Failed to update the ISO database.");
		return 1;
	}
	if (!args.silentMode && batch.hasErrors) {
		// Close the last diagnostic. A following summary supplies its own leading newline.
		std::cerr << (batch.files.empty() ? "\n\n" : "\n");
	}
	if (!args.silentMode && (!batch.hasErrors || !batch.files.empty())) {
		std::cout << UI::Palette::BoldReset << "\nImportISO summary:\n Found:  " << batch.files.size()
			<< "\n New:    " << saved.added << UI::Palette::Reset << "\n\n";
	}
	return batch.hasErrors ? 1 : 0;
}
