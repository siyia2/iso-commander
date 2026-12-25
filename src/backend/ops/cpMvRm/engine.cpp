// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file engine.cpp
 * @brief Shared validation and dispatch for copy, move and removal operations.
 */

module isocmd.backend.ops.cpMvRm.engine;

import std;
import isocmd.backend.platform.fileOwnership;
import isocmd.backend.platform.posix;
import isocmd.backend.infra.cancellation;
import isocmd.backend.display.themes;
import isocmd.backend.ops.shared.results;
import isocmd.backend.display.sourcePath;
import isocmd.backend.text.manipulation;

/**
 * @brief Record one failure in the worker's batch and shared counters.
 */
void OperationContext::fail(std::string message, bool cancelled) {
	reporter.addError(std::move(message));
	if (cancelled && cancelledTasks) {
		cancelledTasks->fetch_add(1, std::memory_order_relaxed);
	}
	if (failedTasks) {
		failedTasks->fetch_add(1, std::memory_order_acq_rel);
	}
	operationSuccessful.store(false, std::memory_order_release);
}

/** @brief Classify source, destination and cleanup errors for transfer diagnostics. */
enum class TransferError { SameFile, SourceCollision, MissingFile, Exists, RemoveSource };

/**
 * @brief Report a validation or source cleanup failure.
 */
static void reportErrorCpMvRm(OperationContext& ctx, TransferError errorType,
                              std::string_view srcDir, std::string_view srcFile,
                              std::string_view destDir = {}) {
	const auto vt = getVerboseTheme();
	const auto label = resolveVerboseTheme().label;
	const std::string displaySrc = buildDisplaySrc(srcDir, srcFile);

	std::string errorMsg;
	errorMsg.reserve(256 + displaySrc.size());

	errorMsg.append(vt.red).append("✗ ");
	if (errorType == TransferError::SameFile) {
		appendText(errorMsg, {vt.yellow, srcDir, "/", srcFile, label, ": ", vt.red, "SameFile"});
	} else if (errorType == TransferError::SourceCollision) {
		appendText(errorMsg, {vt.yellow, displaySrc, label, " → ", vt.yellow, destDir, srcFile, label, ": ",
		                      vt.red, "SelectedSource"});
	} else if (errorType == TransferError::Exists) {
		appendText(errorMsg, {vt.yellow, displaySrc, label, " → ", vt.yellow, destDir, srcFile, label, ": ",
		                      vt.red, "ISOalrExists (use -o)"});
	} else if (errorType == TransferError::RemoveSource) {
		appendText(errorMsg, {vt.yellow, displaySrc, label, ": ", vt.red, "RemoveSrcFailed"});
	} else {
		appendText(errorMsg, {vt.yellow, displaySrc, label, ": ", vt.purple, "MissingFile"});
	}
	errorMsg.append(vt.reset);
	ctx.fail(std::move(errorMsg));
}

/**
 * @brief Logs the final result of a move or copy operation.
 *
 * Updates the reporter and the operation-context counters.
 */
bool logOperationResult(OperationContext& ctx, const TransferPaths& paths,
                        bool success, const std::error_code& ec) {
	const auto& [src, dst, srcDir, srcFile, destDirProcessed, destFile] = paths;
	if (success && ctx.changeOwnership) {
		ctx.changeOwnership(dst);
	}
	const CpMvRmColors colors = getCpMvRmColors();
	const std::string displaySrc = buildDisplaySrc(srcDir, srcFile);

	std::string msg;
	msg.reserve(160 + displaySrc.size() + destDirProcessed.size() + destFile.size());
	if (!success || ec) {
		const bool cancelled = ec == std::errc::operation_canceled;
		const std::string_view errorDetail = cancelled ? "Cancelled" :
			(ec == std::errc::permission_denied || ec == std::errc::operation_not_permitted) ? "NoAccess" :
			(ec == std::errc::no_such_file_or_directory) ? "MissingFile" :
			(ec == std::errc::no_space_on_device) ? "NoSpace" : "Failed";

		appendText(msg, {colors.error_label, "✗ ", colors.error_path, displaySrc, colors.success_label, " → ",
		                 colors.error_path, destDirProcessed, destFile, colors.success_label, ": ",
		                 errorDetail == "MissingFile" ? getConversionThemeStrings().missingLabel
		                                              : colors.error_label,
		                 errorDetail, UI::Palette::BoldReset});

		ctx.fail(std::move(msg), cancelled);
	} else {
		appendText(msg, {colors.success_path, "✓ ", displaySrc, colors.success_label, " → ", colors.dest_path,
		                 destDirProcessed, destFile, UI::Palette::BoldReset});

		ctx.reporter.addSuccess(std::move(msg));

		if (ctx.completedTasks) {
			ctx.completedTasks->fetch_add(1, std::memory_order_acq_rel);
		}
	}

	return success;
}

namespace {
	using Destinations = std::vector<fs::path>;

	/**
	 * @brief Parse once per worker so repeated filenames reuse directory paths.
	 */
	Destinations parseDestinationDirs(const std::string& input) {
		Destinations dirs;
		std::string_view remaining(input), value;
		while (nextSemicolonPath(remaining, value)) {
			dirs.emplace_back(value);
		}
		return dirs;
	}

	/** @brief Resolve directory aliases without following the final entry. */
	fs::path entryPath(const fs::path& path) {
		std::error_code ec;
		const auto parent = fs::weakly_canonical(path.has_parent_path() ? path.parent_path() : fs::path("."), ec);
		return ec ? fs::path{} : parent / path.filename();
	}

	/** @brief Compare identities without following the destination's final symlink. */
	bool sameIdentity(const posix::Stat& a, const posix::Stat& b) {
		return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
	}

	/** @brief Reject the source entry itself and a symlink source's referent. */
	bool unsafeDestination(const fs::path& source, const fs::path& destination,
		const posix::Stat& src, const posix::Stat& dst, bool move) {
		posix::Stat entry{}, a{}, b{};
		if (posix::lstat(source.c_str(), &entry) != 0) {
			return true;
		}
		if (!sameIdentity(entry, dst) && !sameIdentity(src, dst)) {
			return false;
		}
		if (!sameIdentity(entry, src) || move) {
			return true;
		}
		// Distinct hardlinks are safe to replace by an independent copy.
		return posix::stat((source.has_parent_path() ? source.parent_path() : fs::path(".")).c_str(), &a) != 0 ||
			posix::stat(destination.parent_path().c_str(), &b) != 0 ||
			(sameIdentity(a, b) && source.filename() == destination.filename());
	}

	/**
	 * Keep the legacy buffered-copy behavior for symbolic links and multiply
	 * linked sources: renaming them would change the independence of the output.
	 */
	/**
	 * @brief Check whether the last destination can receive the source by rename.
	 */
	bool canRenameMultiDestSource(const fs::path& srcPath, posix::Stat& st) {
		return posix::lstat(srcPath.c_str(), &st) == 0 &&
			posix::isRegular(st.st_mode) && st.st_nlink == 1;
	}

	/**
	 * Prefer the last eligible destination on the source filesystem. st_dev
	 * is only a hint: rename can still fail across mount/subvolume boundaries.
	 */
	/**
	 * @brief Choose an eligible destination for the final rename in a multi-target move.
	 */
	std::optional<std::size_t> selectFinalRenameDestination(
		const fs::path& srcPath,
		const Destinations& destDirs,
		bool overwriteExisting
	) {
		posix::Stat sourceStat {};
		if (!canRenameMultiDestSource(srcPath, sourceStat)) {
			return std::nullopt;
		}

		for (std::size_t i = destDirs.size(); i > 0; --i) {
			const auto& dir = destDirs[i - 1];
			posix::Stat destStat {};
			if (posix::stat(dir.c_str(), &destStat) != 0 ||
				destStat.st_dev != sourceStat.st_dev) {
				continue;
			}

			const fs::path destPath = dir / srcPath.filename();
			std::error_code ec;
			const auto status = fs::symlink_status(destPath, ec);
			const bool exists = fs::exists(status);
			if (ec == std::errc::no_such_file_or_directory) {
				ec.clear();
			}
			if (ec || (exists && !overwriteExisting)) {
				continue;
			}
			posix::Stat entry{};
			if (exists && (posix::lstat(destPath.c_str(), &entry) != 0 ||
				unsafeDestination(srcPath, destPath, sourceStat, entry, true))) {
				continue;
			}
			if (exists && (fs::is_directory(status) || ec)) {
				continue;
			}
			return i - 1;
		}
		return std::nullopt;
	}

	/**
	 * Unlike a single-destination move, leave a failed rename to the normal
	 * multi-destination copy/cleanup path so its error semantics stay unchanged.
	 */
	/**
	 * @brief Per-source transfer state. Only a successful fallback copy in a
	 * multi-destination move can require deferred removal of the source.
	 */
	struct Transfer {
		OperationContext& ctx;
		const FileOperationOptions& options;
		FileOperationProgress& progress;
		const fs::path& source;
		std::string_view dir;
		std::string_view name;
		std::size_t bytes;
		bool removeAfterCopy = false;

		/**
		 * @brief Queue a successful output or eligible conflict for database import.
		 */
		void collect(const fs::path& path) const {
			std::lock_guard lock(progress.destPathsMutex);
			progress.importableDestPaths.push_back(path.string());
		}

		/**
		 * @brief Keep regular-file conflicts eligible for database import.
		 */
		void reportConflict(const TransferPaths& paths) const {
			std::error_code ec;
			const auto status = fs::symlink_status(paths.destPath, ec);
			if (!ec && fs::is_regular_file(status) &&
			    !GlobalState::g_operationCancelled.load(std::memory_order_acquire)) {
				collect(paths.destPath);
			}
			reportErrorCpMvRm(ctx, TransferError::Exists, dir, name, paths.destDirProcessed);
		}

		/**
		 * @brief Compare file identities before rename or buffered copy. An alias
		 * must never count as a successful copy permitting deferred source removal.
		 */
		bool ready(const TransferPaths& paths) const {
			posix::Stat src{}, dst{};
			if (posix::stat(source.c_str(), &src) != 0) {
				reportErrorCpMvRm(ctx, TransferError::MissingFile, dir, name);
			} else if (posix::lstat(paths.destPath.c_str(), &dst) != 0) {
				const int error = posix::error();
				if (error == posix::kENOENT) {
					if (!options.protectedSources.contains(entryPath(paths.destPath))) {
						return true;
					}
					reportErrorCpMvRm(ctx, TransferError::SourceCollision, dir, name, paths.destDirProcessed);
					return false;
				}
				return logOperationResult(ctx, paths, false, {error, std::generic_category()});
			} else if (unsafeDestination(source, paths.destPath, src, dst, options.operation == FileOperation::Move)) {
				reportErrorCpMvRm(ctx, TransferError::SameFile, dir, name);
			} else if (options.overwriteExisting) {
				if (!options.protectedSources.contains(entryPath(paths.destPath))) {
					return true;
				}
				reportErrorCpMvRm(ctx, TransferError::SourceCollision, dir, name, paths.destDirProcessed);
			} else {
				reportConflict(paths);
			}
			return false;
		}

		/**
		 * @brief Revalidate the source and destination immediately before consuming the source.
		 */
		bool renameLast(const TransferPaths& paths) const {
			posix::Stat st{};
			if (!canRenameMultiDestSource(source, st)) {
				return false;
			}
			posix::Stat dst{};
			if (posix::lstat(paths.destPath.c_str(), &dst) == 0) {
				if (unsafeDestination(source, paths.destPath, st, dst, true)) {
					return false;
				}
			} else if (posix::error() != posix::kENOENT) {
				return false;
			}
			if (GlobalState::g_operationCancelled.load(std::memory_order_acquire)) {
				return false;
			}
			return renameTransfer(ctx, paths, bytes);
		}

		/**
		 * @brief Record the destination only after successful dispatch.
		 */
		void send(const fs::path& destination, bool single, bool last) {
			const std::string_view display = destination.native();
			const auto split = display.find_last_of('/') + 1;
			const TransferPaths paths{source, destination, dir, name, display.substr(0, split), display.substr(split)};
			if (!ready(paths)) {
				return;
			}
			const bool move = options.operation == FileOperation::Move;
			if (move && single) {
				if (!performMoveOperation(ctx, paths, bytes)) {
					return;
				}
			} else if (last && renameLast(paths)) {
				removeAfterCopy = false;
			} else {
				if (!performBufferedCopyOperation(ctx, paths)) {
					return;
				}
				removeAfterCopy = move;
			}
			collect(destination);
		}

		/**
		 * @brief Preserve input order except for a same-device destination visited last.
		 */
		void run(const Destinations& dirs) {
			const auto last = options.operation == FileOperation::Move && dirs.size() > 1
				? selectFinalRenameDestination(source, dirs, options.overwriteExisting) : std::nullopt;
			const auto filename = source.filename();
			for (std::size_t i = 0; i < dirs.size(); ++i) {
				if (i != last) {
					send(dirs[i] / filename, dirs.size() == 1, false);
				}
			}
			if (last) {
				send(dirs[*last] / filename, false, true);
			}

			std::error_code ec;
			if (removeAfterCopy && !fs::remove(source, ec)) {
				reportErrorCpMvRm(ctx, TransferError::RemoveSource, dir, name);
			}
		}
	};
} // namespace

/** @brief Record selected paths and symlink targets before any worker can replace a destination. */
void protectTransferSources(FileOperationOptions& options, const std::unordered_set<int>& indices) {
	if (options.operation == FileOperation::Remove) {
		return;
	}
	for (int index : indices) {
		const fs::path source(options.isoFiles[index - 1]);
		if (auto entry = entryPath(source); !entry.empty()) {
			options.protectedSources.insert(std::move(entry));
		}
		std::error_code ec;
		if (auto target = fs::canonical(source, ec); !ec) {
			options.protectedSources.insert(std::move(target));
		}
	}
}

/**
 * @brief Handles copy, move, or delete operations for a chunk of ISO files.
 *
 * Creates a batch reporter and operation context, processes each selected
 * file, restores ownership of newly created files to the invoking user,
 * and flushes pending report messages before returning.
 *
 * @param options File-operation options.
 * @param chunk 1-based indices into options.isoFiles.
 * @param progress Progress and accounting object.
 */
void executeFileOperationChunk(
	const FileOperationOptions& options,
	const std::vector<int>& chunk,
	FileOperationProgress& progress
) {
	// Thread-local batched reporter.
	BatchReporter reporter;

	std::atomic<bool> operationSuccessful(true);

	// Resolve the real user for ownership changes.
	const auto [real_uid, real_gid] = invokingOwner();

	OperationContext ctx{
		.reporter = reporter,
		.completedTasks = &progress.completedTasks,
		.failedTasks = &progress.failedTasks,
		.operationSuccessful = operationSuccessful,
		.changeOwnership = [&](const fs::path& path) {
			posix::chown(path.c_str(), real_uid, real_gid);
		},
		.completedBytes = &progress.completedBytes,
		.cancelledTasks = progress.cancelledTasks,
		.recovery = &progress.recovery,
	};

	// Parse destinations.
	const auto destinations = parseDestinationDirs(options.destinationInput);
	for (int index : chunk) {
		const fs::path source(options.isoFiles[index - 1]);
		const auto [dir, name] = extractDirectoryAndFilename(source.native(), "cp_mv_rm");
		if (!fs::exists(source)) {
			reportErrorCpMvRm(ctx, TransferError::MissingFile, dir, name);
			continue;
		}

		posix::Stat st{};
		const auto bytes = posix::stat(source.c_str(), &st) == 0 ? std::size_t(st.st_size) : 0;
		if (options.operation == FileOperation::Remove) {
			performDeleteOperation(ctx, source, dir, name, bytes);
		} else {
			Transfer transfer{ctx, options, progress, source, dir, name, bytes};
			transfer.run(destinations);
		}
	}

	// Flush any remaining batched messages.
	reporter.flush();
}
