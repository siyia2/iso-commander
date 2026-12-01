// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.platform.posix;
import isocmd.input.lineEditor;
import isocmd.core.globalMutexes;
import isocmd.core.cancellation;
import isocmd.input.history;
import isocmd.input.inputHandling;
import isocmd.input.terminalControl;
import isocmd.input.promptCompletion;
import isocmd.ops.cpMvRm;
import isocmd.proc.process;
import isocmd.search.search;
import isocmd.ui.display.display;
import isocmd.ui.interface.pagination;
import isocmd.ui.display.themes;
import isocmd.ui.info.verbose;
import isocmd.util.sort;
import isocmd.util.stringManipulation;

// Declarations used only by this file (moved out of the module interface).
void reportErrorCpMvRm(
    OperationContext& ctx,
    std::string_view errorType,
    std::string_view srcDir,
    std::string_view srcFile,
    std::string_view destDir,
    std::string_view errorDetail
);

namespace fs = std::filesystem;

/**
 * @brief Constructs formatted display entries for selected ISO files.
 *
 * @param indexChunks Chunks of indices pointing to selected files.
 * @param isoFiles Full list of available ISO file paths.
 * @return Formatted strings ready for console output.
 */
std::vector<std::string> generateIsoEntries(
    const std::vector<std::vector<int>>& indexChunks,
    const std::vector<std::string>& isoFiles
)
{

	std::vector<std::string> entries;

	const CpMvRmColors colors = getCpMvRmColors();

	for (const auto& chunk : indexChunks) {
		for (int index : chunk) {
			if (index <= 0 || static_cast<std::size_t>(index) > isoFiles.size()) {
				continue;
			}

			auto [isoDir, filename] =
			    extractDirectoryAndFilename(isoFiles[index - 1], "cp_mv_rm");

			std::string entry;
			entry.reserve(isoDir.length() + filename.length() + 64);

			entry += colors.arrow;
			entry += "-> ";

			if (!displayConfig::toggleNamesOnly) {
				entry += colors.dir;
				entry.append(isoDir);
				entry += "/";
			}

			entry += colors.iso;
			entry.append(filename);
			entry += UI::Palette::BoldReset;
			entry += '\n';

			entries.push_back(std::move(entry));
		}
	}

	return entries;

}

/**
 * @brief Validates a Linux filesystem path.
 *
 * Checks absolute format, control characters, blank content, directory type,
 * and read/execute accessibility. Missing paths may be accepted for creation.
 *
 * @param path Filesystem path to validate.
 * @param allowMissing Accept a missing path before destination creation.
 * @return Empty if valid, otherwise a color-coded error message.
 */
static std::string validateLinuxPath(const std::string& path, bool allowMissing = false)
{

	const CpMvRmColors colors = getCpMvRmColors();

	auto makeError = [&](const std::string& msg) -> std::string {

		return msg + std::string(UI::Palette::PromptBoldAlt);

	};

	if (path.empty() || path[0] != '/') {
		return makeError(
		    std::string(colors.error_label) +
		    "Error: Path " +
		    std::string(colors.error_path) +
		    "'" + path + "'" +
		    std::string(colors.error_label) +
		    " must be absolute (start with '/')."
		);
	}

	for (char c : path) {
		if (std::iscntrl(static_cast<unsigned char>(c))) {
			return makeError(
			    std::string(colors.error_label) +
			    "Error: Control characters in path " +
			    std::string(colors.error_path) +
			    "'" + path + "'" +
			    std::string(colors.error_label) + "."
			);
		}
	}

	if (path.find_first_not_of(" \t") == std::string::npos) {
		return makeError(
		    std::string(colors.error_label) +
		    "Error: Path " +
		    std::string(colors.error_path) +
		    "'" + path + "'" +
		    std::string(colors.error_label) +
		    " is blank."
		);
	}

	posix::Stat pathStat {};

	if (posix::stat(path.c_str(), &pathStat) != 0) {
		const int error = posix::error();
		if (allowMissing && error == posix::kENOENT) {
			return {};
		}
		if (error == posix::kEACCES || error == posix::kEPERM) {
			return makeError(
			    std::string(colors.error_label) +
			    "Error: Permission denied accessing path " +
			    std::string(colors.error_path) +
			    "'" + path + "'" +
			    std::string(colors.error_label) + "."
			);
		}

		return makeError(
		    std::string(colors.error_label) +
		    "Error: Path " +
		    std::string(colors.error_path) +
		    "'" + path + "'" +
		    std::string(colors.error_label) +
		    " cannot be accessed: " + std::error_code(error, std::generic_category()).message() + "."
		);
	}

	if (!posix::isDirectory(pathStat.st_mode)) {
		return makeError(
		    std::string(colors.error_label) +
		    "Error: " +
		    std::string(colors.error_path) +
		    "'" + path + "'" +
		    std::string(colors.error_label) +
		    " is not a directory."
		);
	}

	// Verify the directory is actually accessible (readable + executable).
	if (posix::access(path.c_str(), posix::kR_OK | posix::kX_OK) != 0) {
		return makeError(
		    std::string(colors.error_label) +
		    "Error: Permission denied accessing path " +
		    std::string(colors.error_path) +
		    "'" + path + "'" +
		    std::string(colors.error_label) + "."
		);
	}

	return {};

}

/**
 * @brief Configures line-editor keybindings, signal handlers, and history for a prompt iteration.
 *
 * @param ctx Prompt context containing operation flags and history settings.
 * @param isPageTurn Indicates whether the current line editor invocation is a page turn.
 */
static void configureCpMvLineEditorEnv(CpMvPromptContext& ctx, const bool& isPageTurn)
{

	enable_ctrl_d();
	setupSignalHandlerCancellations();

	RestoreLineEditorBuffer();
	editorBindKeySequence("\033", exit_handler);

	if (!ctx.isCopy) {
		ctx.umountMvRmBreak = true;
	}

	if (!isPageTurn) {
		editorClearHistory();
		ctx.filterHistory = false;
		loadHistory(ctx.filterHistory);
	}

}

/**
 * @brief Builds the formatted line editor prompt suffix for Copy/Move destination selection.
 *
 * @param ctx Prompt context providing operation color and description.
 * @return Formatted prompt string with line editor color escape sequences.
 */
static std::string buildCpMvPromptSuffix(const CpMvPromptContext& ctx)
{

	const CpMvRmColors colors = getCpMvRmColors();

	const std::string green =
	    "\001" + std::string(colors.prompt_green) + "\002";

	const std::string blue =
	    "\001" + std::string(colors.prompt_blue) + "\002";

	const std::string reset =
	    "\001" + std::string(UI::Palette::BoldReset) + "\002";

	std::string prompt(green);
	prompt
	    .append("FolderPaths")
	    .append(blue)
	    .append(" ↵ for selected ")
	    .append(green)
	    .append("ISO")
	    .append(blue)
	    .append(" to be ")
	    .append(ctx.operationColor)
	    .append(ctx.operationDescription)
	    .append(blue)
	    .append(" into, ? for help:\n")
	    .append(reset);
	return prompt;

}

/**
 * @brief Trims leading and trailing horizontal whitespace from a path token in place.
 *
 * @param token Path token string to trim.
 */
static void trimPathToken(std::string& token)
{

	token.erase(0, token.find_first_not_of(" \t"));
	token.erase(token.find_last_not_of(" \t") + 1);

}

/**
 * @brief Assigns ownership of a newly created directory when invoked via sudo.
 *
 * Keep the inherited group on setgid directories. Never change existing
 * directories or override the permissions selected by umask/default ACLs.
 */
static std::error_code setNewDestinationOwner(const fs::path& path,
    posix::uid_t uid, posix::gid_t gid)
{

	if (posix::geteuid() != 0 ||
	    (uid == posix::geteuid() && gid == posix::getegid())) {
		return {};
	}

	const int fd = posix::open(path.c_str(),
	    posix::kO_RDONLY | posix::kO_DIRECTORY | posix::kO_NOFOLLOW | posix::kO_CLOEXEC);
	if (fd < 0) {
		return {posix::error(), std::generic_category()};
	}

	std::error_code ec;
	posix::Stat st{};
	if (posix::fstat(fd, &st) != 0) {
		ec = {posix::error(), std::generic_category()};
	} else {
		const auto inheritedGroup = (st.st_mode & static_cast<unsigned>(fs::perms::set_gid))
		    ? st.st_gid : gid;
		if ((st.st_uid != uid || st.st_gid != inheritedGroup) &&
		    posix::fchown(fd, uid, inheritedGroup) != 0) {
			ec = {posix::error(), std::generic_category()};
		}
	}
	posix::close(fd);
	return ec;

}

/**
 * @brief Creates missing destination components from the nearest existing parent.
 *
 * create_directory uses normal mkdir permissions (0777 filtered by umask and
 * default ACLs). Ownership is adjusted only for components created by this call.
 */
static std::error_code createDestinationDirectories(const fs::path& path,
    posix::uid_t uid, posix::gid_t gid)
{

	std::vector<fs::path> missing;
	std::error_code ec;
	for (auto current = path; ; current = current.parent_path()) {
		const auto status = fs::status(current, ec);
		if (fs::is_directory(status)) {
			break;
		}
		if (ec && ec != std::errc::no_such_file_or_directory) {
			return ec;
		}
		if (fs::exists(status) || current.empty() || current == current.parent_path()) {
			return std::make_error_code(std::errc::not_a_directory);
		}
		// A trailing slash denotes the same directory as its parent path.
		if (current.has_filename()) {
			missing.push_back(current);
		}
	}

	for (auto it = missing.rbegin(); it != missing.rend(); ++it) {
		const bool created = fs::create_directory(*it, ec);
		if (ec) {
			return ec;
		}
		if (created) {
			if (auto ownerError = setNewDestinationOwner(*it, uid, gid); ownerError) {
				return ownerError;
			}
		}
	}
	return {};

}

/**
 * @brief Parses and validates semicolon-delimited Linux destination paths.
 *
 * Trims each semicolon-separated token, validates it with validateLinuxPath(),
 * creates missing directories after validating the path list, and rebuilds a
 * normalized semicolon-joined path string. Validation or creation errors are
 * recorded in @p invalidPathError.
 *
 * @param rawPathsInput Raw path list with any trailing overwrite flag stripped.
 * @param normalizedPaths Output string receiving trimmed, valid paths joined by ';'.
 * @param invalidPathError Output error message when validation fails.
 * @return true if all tokens are valid, false otherwise.
 */
static bool parseAndValidateDestPaths(
    const std::string& rawPathsInput,
    std::string& normalizedPaths,
    std::string& invalidPathError)
{

	normalizedPaths.clear();
	invalidPathError.clear();

	std::istringstream iss(rawPathsInput);
	std::string token;
	std::vector<std::string> paths;

	while (std::getline(iss, token, ';')) {
		trimPathToken(token);

		std::string err = validateLinuxPath(token, true);
		if (!err.empty()) {
			invalidPathError = std::move(err);
			return false;
		}

		paths.push_back(std::move(token));
	}

	posix::uid_t uid;
	posix::gid_t gid;
	std::string username, groupname;
	getRealUserId(uid, gid, username, groupname);
	const auto colors = getCpMvRmColors();
	for (const auto& path : paths) {
		if (const auto ec = createDestinationDirectories(path, uid, gid); ec) {
			invalidPathError = std::string(colors.error_label) +
			    "Error: Cannot create destination " + std::string(colors.error_path) +
			    "'" + path + "'" + std::string(colors.error_label) +
			    ": " + ec.message() + "." + std::string(UI::Palette::PromptBoldAlt);
			return false;
		}
		if (auto err = validateLinuxPath(path); !err.empty()) {
			invalidPathError = std::move(err);
			return false;
		}
		if (!normalizedPaths.empty()) {
			normalizedPaths += ';';
		}
		normalizedPaths += path;
	}

	return true;

}

/**
 * @brief Handles non-control Copy/Move input, path validation, and history persistence.
 *
 * @param ctx Prompt context updated with validated paths and overwrite flag.
 * @param userInput Raw line returned by paginated line editor display.
 * @param shouldContinue Loop control flag cleared when a valid destination is accepted.
 */
static void processCpMvInput(
    CpMvPromptContext& ctx,
    const std::string& userInput,
    bool& shouldContinue)
{

	if (userInput.empty()) {
		return;
	}

	const bool hasOverwriteFlag =
	    userInput.size() >= 3 &&
	    userInput.substr(userInput.size() - 3) == " -o";

	const std::string rawPathsInput = hasOverwriteFlag
	    ? userInput.substr(0, userInput.size() - 3)
	    : userInput;

	std::string pathsInput;
	std::string invalidPathError;

	if (!parseAndValidateDestPaths(rawPathsInput, pathsInput, invalidPathError)) {
		verboseSets.uniqueErrorTokenMessages.insert(invalidPathError);
		ctx.userDestDir.clear();
		resetLineEditorPagination();
		return;
	}

	// Input such as " -o" leaves no paths at all.
	if (pathsInput.empty()) {
		ctx.userDestDir.clear();
		return;
	}

	ctx.overwriteExisting = hasOverwriteFlag;
	ctx.userDestDir = pathsInput;

	editorAddHistory(pathsInput);
	saveHistory(ctx.filterHistory);

	shouldContinue = false;

}

/**
 * @brief Runs a single Copy/Move prompt iteration and updates loop state.
 *
 * @param ctx Prompt context.
 * @param entries Sorted ISO entry list for display.
 * @param currentPage Current pagination page index.
 * @param shouldContinue Loop control flag updated on exit, cancel, or completion.
 */
static void handleCpMvIteration(
    CpMvPromptContext& ctx,
    const std::vector<std::string>& entries,
    std::size_t& currentPage,
    bool& shouldContinue)
{

	bool isPageTurn = false;
	auto setupEnv = [&]() {

		configureCpMvLineEditorEnv(ctx, isPageTurn);

	};

	const std::string promptPrefix = "\n";
	const std::string promptSuffix = buildCpMvPromptSuffix(ctx);

	std::string userInput;
	{
		EditorKeyBindGuard keyGuard;
		EditorStartupHookGuard hookGuard;

		userInput = handlePaginatedDisplay(
		    entries,
		    promptPrefix,
		    promptSuffix,
		    setupEnv,
		    isPageTurn,
		    currentPage,
		    false
		);
	}

	if (userInput == "EOF_SIGNAL") {
		shouldContinue = false;
		return;
	}

	if (userInput == "?") {
		constexpr bool import2ISO = false;
		constexpr bool isCpMv = true;

		helpSearches(isCpMv, import2ISO, ctx.isCopy);
		ctx.userDestDir.clear();
		return;
	}

	if (userInput == "\x1b") {
		ctx.umountMvRmBreak = false;
		ctx.userDestDir.clear();
		editorClearHistory();
		shouldContinue = false;
		return;
	}

	processCpMvInput(ctx, userInput, shouldContinue);

}

/**
 * @brief Prompts for destination directories or routes to deletion confirmation.
 *
 * In Copy/Move mode, validates and creates destination directories, handles pagination, processes
 * overwrite flags (-o), and manages line-editor history.
 *
 * In Delete mode, delegates to handleDeleteOperation().
 *
 * @param ctx Prompt context.
 * @return Validated destination path(s), or an empty string if canceled.
 */
std::string userDestDirCpMv(CpMvPromptContext& ctx)
{

	PendingLineEditorTextClearGuard pendingTextGuard;

	editorCompletionHook = nullptr;

	std::vector<std::string> entries =
	    generateIsoEntries(ctx.indexChunks, ctx.isoFiles);

	sortFilesCaseInsensitive(entries);
	clearScrollBuffer();

	reset_custom_keybindingsForCpMvWrite2Usb();

	// Restore the previous line editor completion mode on every exit path.
	EditorCompletionModeGuard completeModeGuard;

	bool shouldContinue = true;
	std::size_t currentPage = 0;

	while (shouldContinue) {
		resetLineEditorPagination();
		RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = 1;

		if (!ctx.isDelete) {
			handleCpMvIteration(ctx, entries, currentPage, shouldContinue);
		} else {
			const bool proceedWithDelete = handleDeleteOperation(
			    ctx.isoFiles,
			    ctx.indexChunks,
			    ctx.umountMvRmBreak,
			    ctx.abortDel
			);

			if (!proceedWithDelete) {
				ctx.userDestDir.clear();
			}

			shouldContinue = false;
		}
	}

	resetLineEditorPagination();
	return ctx.userDestDir;

}

/**
 * @brief Reports a categorized copy/move/delete error.
 *
 * Builds a color-coded error message, adds it to the reporter, increments
 * failedTasks, and marks the operation unsuccessful.
 */
void reportErrorCpMvRm(
    OperationContext& ctx,
    std::string_view errorType,
    std::string_view srcDir,
    std::string_view srcFile,
    std::string_view destDir,
    std::string_view errorDetail
)
{

	const auto vt = getVerboseTheme();
	const auto label = resolveVerboseTheme().label;
	const std::string displaySrc = buildDisplaySrc(srcDir, srcFile);

	std::string errorMsg;
	errorMsg.reserve(256 + displaySrc.size() + errorDetail.size());

	errorMsg.append(vt.red).append("✗ ");
	if (errorType == "same_file") {
		errorMsg.append(vt.yellow).append(srcDir).append("/").append(srcFile)
		        .append(label).append(": ").append(vt.red).append("SameFile");
	} else if (errorType == "source_missing") {
		errorMsg.append(vt.yellow).append(displaySrc)
		        .append(label).append(": ").append(vt.purple).append("MissingFile");
	} else if (errorType == "overwrite_failed") {
		errorMsg.append(vt.yellow).append(destDir).append(srcFile)
		        .append(label).append(": ").append(vt.red).append("OverwriteFailed");
	} else if (errorType == "file_exists") {
		errorMsg.append(vt.yellow).append(displaySrc)
		        .append(label).append(" → ")
		        .append(vt.yellow).append(destDir).append(srcFile)
		        .append(label).append(": ").append(vt.red).append("ISOalrExists (-o)");
	} else if (errorType == "remove_after_move") {
		errorMsg.append(vt.yellow).append(displaySrc)
		        .append(label).append(": ").append(vt.red).append("RemoveSrcFailed");
	} else if (errorType == "missing_file") {
		errorMsg.append(vt.yellow).append(displaySrc)
		        .append(label).append(": ").append(vt.purple).append("MissingFile");
	} else {
		errorMsg.append(errorDetail);
	}
	errorMsg.append(vt.reset);

	ctx.reporter.addError(std::move(errorMsg));

	if (ctx.failedTasks) {
		ctx.failedTasks->fetch_add(1, std::memory_order_acq_rel);
	}

	ctx.operationSuccessful.store(false, std::memory_order_release);

}

/**
 * @brief Logs the final result of a move or copy operation.
 *
 * Updates the reporter and the operation-context counters.
 */
void logOperationResult(
    OperationContext& ctx,
    bool success,
    bool cancelled,
    const std::error_code& ec,
    std::string_view srcDir,
    std::string_view srcFile,
    std::string_view destDirProcessed,
    std::string_view destFile
)
{

	const CpMvRmColors colors = getCpMvRmColors();
	const std::string displaySrc = buildDisplaySrc(srcDir, srcFile);

	if (!success || ec) {
		if (cancelled && ctx.cancelledTasks) ctx.cancelledTasks->fetch_add(1, std::memory_order_relaxed);
		const std::string_view errorDetail = cancelled ? "Cancelled" :
		    (ec == std::errc::permission_denied || ec == std::errc::operation_not_permitted) ? "NoAccess" :
		    (ec == std::errc::no_such_file_or_directory) ? "MissingFile" :
		    (ec == std::errc::no_space_on_device) ? "NoSpace" : "Failed";

		std::string msg;
		msg.reserve(
		    128 + displaySrc.size() +
		    destDirProcessed.size() +
		    errorDetail.size()
		);

		msg.append(colors.error_label).append("✗ ")
		   .append(colors.error_path).append(displaySrc)
		   .append(colors.success_label).append(" → ")
		   .append(colors.error_path).append(destDirProcessed).append(destFile)
		   .append(colors.success_label).append(": ")
		   .append(errorDetail == "MissingFile" ? getConversionThemeStrings().missingLabel : colors.error_label)
		   .append(errorDetail)
		   .append(UI::Palette::BoldReset);

		ctx.reporter.addError(std::move(msg));

		if (ctx.failedTasks) {
			ctx.failedTasks->fetch_add(1, std::memory_order_acq_rel);
		}

		ctx.operationSuccessful.store(false, std::memory_order_release);
	} else {
		std::string msg;
		msg.reserve(128 + displaySrc.size() + destDirProcessed.size() + destFile.size());

		msg.append(colors.success_path).append("✓ ").append(displaySrc)
		   .append(colors.success_label).append(" → ")
		   .append(colors.dest_path).append(destDirProcessed).append(destFile)
		   .append(UI::Palette::BoldReset);

		ctx.reporter.addSuccess(std::move(msg));

		if (ctx.completedTasks) {
			ctx.completedTasks->fetch_add(1, std::memory_order_acq_rel);
		}
	}

	// Batching happens automatically inside reporter.addSuccess/addError.

}

namespace {

	/**
	 * @brief Parses a semicolon-separated list of destination directories.
	 *
	 * Empty entries produced by a trailing semicolon are preserved, matching
	 * the original inline parsing behaviour.
	 *
	 * @param userDestDir Semicolon-separated destination directory string.
	 * @return Normalized destination directory strings in input order.
	 */
	std::vector<std::string> parseDestinationDirs(
	    const std::string& userDestDir
	)
	{

		std::vector<std::string> destDirs;

		std::istringstream iss(userDestDir);
		std::string destDir;

		while (std::getline(iss, destDir, ';')) {
			destDirs.push_back(fs::path(destDir).string());
		}

		return destDirs;

	}

	/**
	 * @brief Checks whether a source/destination pair may proceed.
	 *
	 * Checks same-file, source-missing, and destination-exists conditions.
	 * Existing destinations are not removed here; overwrite is performed by
	 * the eventual copy/rename operation.
	 *
	 * @param ctx Operation context for error reporting.
	 * @param params Destination-check parameters.
	 * @return True if the operation may proceed.
	 */
	bool isDestinationReadyForCopyMove(
	    OperationContext& ctx,
	    DestinationCheckParams& params
	)
	{

		const TransferPaths& paths = params.paths;

		if (fs::absolute(paths.srcPath) == fs::absolute(paths.destPath)) {
			reportErrorCpMvRm(
			    ctx, "same_file",
			    paths.srcDir, paths.srcFile,
			    "", ""
			);

			return false;
		}

		++params.state.validDestinations;

		if (!fs::exists(paths.srcPath)) {
			reportErrorCpMvRm(
			    ctx, "source_missing",
			    paths.srcDir, paths.srcFile,
			    "", ""
			);

			return false;
		}

		if (!fs::exists(paths.destPath)) {
			return true;
		}

		if (!params.overwriteExisting) {
			reportErrorCpMvRm(
			    ctx, "file_exists",
			    paths.srcDir, paths.srcFile,
			    paths.destDirProcessed, ""
			);

			return false;
		}

		// The existing destination is replaced only after a successful copy.
		return true;

	}

	// Keep the legacy buffered-copy behavior for symbolic links and multiply
	// linked sources: renaming them would change the independence of the output.
	bool canRenameMultiDestSource(const fs::path& srcPath, posix::Stat& st)
	{
		return posix::lstat(srcPath.c_str(), &st) == 0 &&
		       posix::isRegular(st.st_mode) && st.st_nlink == 1;
	}

	// Prefer the last eligible destination on the source filesystem. st_dev
	// is only a hint: rename can still fail across mount/subvolume boundaries.
	std::optional<std::size_t> selectFinalRenameDestination(
	    const fs::path& srcPath,
	    const std::vector<std::string>& destDirs,
	    bool overwriteExisting
	)
	{
		posix::Stat sourceStat {};
		if (!canRenameMultiDestSource(srcPath, sourceStat)) return std::nullopt;

		for (std::size_t i = destDirs.size(); i > 0; --i) {
			const fs::path dir(destDirs[i - 1]);
			posix::Stat destStat {};
			if (posix::stat(dir.c_str(), &destStat) != 0 ||
			    destStat.st_dev != sourceStat.st_dev) continue;

			const fs::path destPath = dir / srcPath.filename();
			std::error_code ec;
			const bool exists = fs::exists(destPath, ec);
			if (ec || (exists && !overwriteExisting)) continue;
			if (exists && (fs::equivalent(srcPath, destPath, ec) || ec)) continue;
			if (exists && (fs::is_directory(destPath, ec) || ec)) continue;
			return i - 1;
		}
		return std::nullopt;
	}

	// Unlike a single-destination move, leave a failed rename to the normal
	// multi-destination copy/cleanup path so its error semantics stay unchanged.
	bool tryFinalMultiDestRename(OperationContext& ctx, const DestinationCheckParams& params)
	{
		const auto& paths = params.paths;
		posix::Stat sourceStat {};
		if (!canRenameMultiDestSource(paths.srcPath, sourceStat)) return false;

		std::error_code ec;
		// A rename between equivalent paths can report success without removing
		// the source. Never treat that case as a completed fast-path move.
		if (fs::equivalent(paths.srcPath, paths.destPath, ec)) return false;
		if (GlobalState::g_operationCancelled.load(std::memory_order_acquire)) return false;

		ec.clear();
		fs::rename(paths.srcPath, paths.destPath, ec);
		if (ec) return false;

		if (ctx.completedBytes) {
			ctx.completedBytes->fetch_add(params.fileSize, std::memory_order_relaxed);
		}
		if (ctx.changeOwnership) ctx.changeOwnership(paths.destPath);
		logOperationResult(ctx, true, false, {}, paths.srcDir, paths.srcFile,
		                   paths.destDirProcessed, paths.destFile);
		return true;
	}

	/**
	 * @brief Validates and dispatches one copy/move operation.
	 *
	 * Multi-destination moves copy all but the selected final destination,
	 * which may consume the source by rename. Failed renames use the original
	 * buffered-copy path; the caller cleans up any remaining source.
	 */
	void processCopyMoveDestination(
	    OperationContext& ctx,
	    DestinationCheckParams& params
	)
	{

		if (!isDestinationReadyForCopyMove(ctx, params)) {
			return;
		}

		const TransferPaths& paths = params.paths;

		bool success = false;

		if (params.op == TransferOp::Move && params.destDirCount > 1) {
			if (params.tryFinalRename && tryFinalMultiDestRename(ctx, params)) {
				success = true;
				params.state.sourceRenamed = true;
			} else {
				success = performBufferedCopyOperation(ctx, paths);
				if (success) params.state.atLeastOneCopySucceeded = true;
			}
		} else if (params.op == TransferOp::Move) {
			success = performMoveOperation(ctx, paths, params.fileSize);
		} else {
			success = performBufferedCopyOperation(ctx, paths);
		}

		if (success && params.successfulDestPaths && params.destPathsMutex) {
			std::lock_guard<std::mutex> lock(*params.destPathsMutex);
			params.successfulDestPaths->push_back(paths.destPath.string());
		}

	}

	/**
	 * @brief Removes the source after a successful multi-destination move.
	 *
	 * The source is removed only when at least one destination was valid and at
	 * least one copy succeeded, unless the final rename already removed it.
	 */
	void removeSourceAfterMultiDestMove(
	    OperationContext& ctx,
	    const fs::path& srcPath,
	    std::string_view srcDir,
	    std::string_view srcFile,
	    TransferOp op,
	    std::size_t destDirCount,
	    const MultiDestState& state
	)
	{

		if (!(op == TransferOp::Move &&
		      destDirCount > 1 &&
		      state.validDestinations > 0 &&
		      state.atLeastOneCopySucceeded &&
		      !state.sourceRenamed)) {
			return;
		}

		std::error_code deleteEc;

		if (!fs::remove(srcPath, deleteEc)) {
			reportErrorCpMvRm(
			    ctx,
			    "remove_after_move",
			    srcDir,
			    srcFile,
			    "",
			    deleteEc.message()
			);
		}

	}

} // namespace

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
void handleIsoFileOperation(
    const FileOperationOptions& options,
    const std::vector<int>& chunk,
    FileOperationProgress& progress
)
{

	// Thread-local batched reporter.
	BatchReporter reporter(
	    verboseSets.operationCompleted,
	    verboseSets.operationFailed,
	    GlobalMutexes::globalSetsMutex,
	    50
	);

	std::atomic<bool> operationSuccessful(true);

	// Resolve the real user for ownership changes.
	posix::uid_t real_uid;
	posix::gid_t real_gid;

	std::string real_username;
	std::string real_groupname;

	getRealUserId(
	    real_uid,
	    real_gid,
	    real_username,
	    real_groupname
	);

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
	};

	// Parse destinations.
	const std::vector<std::string> destDirs =
	    parseDestinationDirs(options.userDestDir);

	const TransferOp op =
	    options.isMove ? TransferOp::Move : TransferOp::Copy;

	// Process each selected file.
	for (const int chunkIdx : chunk) {
		const std::string& iso = options.isoFiles[chunkIdx - 1];

		fs::path srcPath(iso);

		if (!fs::exists(srcPath)) {
			auto [isoDir, isoFile] =
			    extractDirectoryAndFilename(srcPath.native(), "cp_mv_rm");

			reportErrorCpMvRm(
			    ctx, "missing_file",
			    isoDir, isoFile,
			    "", ""
			);

			continue;
		}

		auto [srcDir, srcFile] =
		    extractDirectoryAndFilename(srcPath.native(), "cp_mv_rm");

		posix::Stat st {};

		const std::size_t fileSize =
		    (posix::stat(srcPath.c_str(), &st) == 0)
		        ? static_cast<std::size_t>(st.st_size)
		        : 0;

		if (options.isDelete) {
			performDeleteOperation(
			    ctx,
			    srcPath,
			    srcDir,
			    srcFile,
			    fileSize
			);

			continue;
		}

		MultiDestState state;

		const auto renameIndex = op == TransferOp::Move && destDirs.size() > 1
		    ? selectFinalRenameDestination(srcPath, destDirs, options.overwriteExisting)
		    : std::nullopt;

		// Keep the relative order of all other destinations and process the
		// selected rename candidate only after every other copy was attempted.
		for (std::size_t i = 0; i < destDirs.size(); ++i) {
			const std::size_t index = !renameIndex || i < *renameIndex ? i :
			    (i + 1 == destDirs.size() ? *renameIndex : i + 1);
			fs::path destPath = fs::path(destDirs[index]) / srcPath.filename();

			// Use the joined path for display, including its directory separator.
			const std::string_view displayDest = destPath.native();
			const auto fileOffset = displayDest.find_last_of('/') + 1;

			DestinationCheckParams destParams{
				.paths = {
					.srcPath = srcPath,
					.destPath = destPath,
					.srcDir = srcDir,
					.srcFile = srcFile,
					.destDirProcessed = displayDest.substr(0, fileOffset),
					.destFile = displayDest.substr(fileOffset),
				},
				.op = op,
				.overwriteExisting = options.overwriteExisting,
				.fileSize = fileSize,
				.destDirCount = destDirs.size(),
				.tryFinalRename = renameIndex && index == *renameIndex,
				.state = state,
				.successfulDestPaths = &progress.successfulDestPaths,
				.destPathsMutex = &progress.destPathsMutex,
			};

			processCopyMoveDestination(ctx, destParams);
		}

		// Multi-destination move cleanup.
		removeSourceAfterMultiDestMove(
		    ctx,
		    srcPath,
		    srcDir,
		    srcFile,
		    op,
		    destDirs.size(),
		    state
		);
	}

	// Flush any remaining batched messages.
	reporter.flush();

}

std::string buildDisplaySrc(std::string_view srcDir, std::string_view srcFile) {

	if (!displayConfig::toggleNamesOnly) {
		std::string s;
		s.reserve(srcDir.size() + srcFile.size() + 1);
		s.append(srcDir).append("/").append(srcFile);
		return s;
	}
	return std::string(srcFile);

}

EditorFormFeedGuard::~EditorFormFeedGuard() {

	editorBindKey('\f', ignoreEditorKeybinding);

}

EditorKeyBindGuard::~EditorKeyBindGuard() {

	editorBindKey('\f', ignoreEditorKeybinding);
	editorBindKey('\t', ignoreEditorKeybinding);
	editorBindKeySequence("\033", exit_handler);

}

EditorCompletionModeGuard::EditorCompletionModeGuard() : saved(RetainAndRestoreLineEditorBuffer::g_editorCompletionMode) {}

EditorCompletionModeGuard::~EditorCompletionModeGuard() {

	RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = saved;

}

EditorStartupHookGuard::~EditorStartupHookGuard() {

	editorStartupHook = nullptr;

}

BatchReporter::BatchReporter(std::unordered_set<std::string>& globalIsos,
              std::unordered_set<std::string>& globalErrors,
              std::mutex& mutex,
              std::size_t batchSize) : globalIsos_(globalIsos), globalErrors_(globalErrors),
      mutex_(mutex), batchSize_(batchSize) {}

void BatchReporter::addSuccess(std::string msg) {

	localIsos_.push_back(std::move(msg));
	tryFlush();

}

void BatchReporter::addError(std::string msg) {

	localErrors_.push_back(std::move(msg));
	tryFlush();

}

void BatchReporter::flush() {

	if (!localIsos_.empty() || !localErrors_.empty()) {
		std::lock_guard<std::mutex> lock(mutex_);
		globalIsos_.insert(std::make_move_iterator(localIsos_.begin()),
		                  std::make_move_iterator(localIsos_.end()));
		globalErrors_.insert(std::make_move_iterator(localErrors_.begin()),
		                     std::make_move_iterator(localErrors_.end()));
		localIsos_.clear();
		localErrors_.clear();
	}

}

void BatchReporter::tryFlush() {

	if (localIsos_.size() >= batchSize_ || localErrors_.size() >= batchSize_)
	    flush();

}
