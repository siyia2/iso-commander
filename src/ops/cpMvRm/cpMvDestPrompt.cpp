// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.ops.cpMvRm.cpMvDestPrompt;
import isocmd.input.lineEditor.editorGuards;
import isocmd.platform.posix;
import isocmd.input.lineEditor.lineEditor;
import isocmd.core.globalMutexes;
import isocmd.core.cancellation;
import isocmd.input.history;
import isocmd.input.lineEditor.inputHandling;
import isocmd.input.terminalControl;
import isocmd.input.lineEditor.promptCompletion;
import isocmd.ops.cpMvRm.cpMvRm;
import isocmd.proc.process;
import isocmd.search.ui.search;
import isocmd.ui.display.display;
import isocmd.ui.interface.pagination;
import isocmd.ui.display.themes;
import isocmd.ui.info.verbose;
import isocmd.util.sort;
import isocmd.util.stringManipulation;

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
static std::string validateDestinationPath(const std::string& path, bool allowMissing = false)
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
 * Trims each semicolon-separated token, validates it with validateDestinationPath(),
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

		std::string err = validateDestinationPath(token, true);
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
		if (auto err = validateDestinationPath(path); !err.empty()) {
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

