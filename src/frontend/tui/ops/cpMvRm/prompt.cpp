// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file prompt.cpp
 * @brief Interactive transfer destination collection, overwrite selection and deletion confirmation.
 */

module isocmd.frontend.tui.ops.cpMvRm.prompt;

import std;
import isocmd.backend.platform.fileOwnership;
import isocmd.frontend.tui.info.help;
import isocmd.frontend.tui.input.editorGuards;
import isocmd.backend.platform.posix;
import isocmd.frontend.util.editor.lineEditor;
import isocmd.frontend.tui.input.history;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.util.editor.bindings.hotkeys;
import isocmd.frontend.util.editor.bindings.completion;
import isocmd.backend.ops.cpMvRm.engine;

import isocmd.frontend.tui.nav.pagination;
import isocmd.frontend.util.display.themes;
import isocmd.backend.ops.shared.results;
import isocmd.frontend.util.display.sourcePath;
import isocmd.backend.text.sort;
import isocmd.backend.text.strings;

namespace fs = std::filesystem;

namespace {
	using Entries = std::vector<std::string>;

	/**
	 * @brief Resolve and sort selected display paths once per operation.
	 */
	Entries selectedEntries(const FileOperationOptions& options, const std::vector<std::vector<int>>& chunks) {
		Entries entries;
		for (int index : chunks | std::views::join) {
			if (index <= 0 || std::size_t(index) > options.isoFiles.size()) {
				continue;
			}
			auto [dir, name] = extractDirectoryAndFilename(options.isoFiles[index - 1], "cp_mv_rm");
			entries.push_back(buildDisplaySrc(dir, name));
		}
		sortFilesCaseInsensitive(entries);
		return entries;
	}

	/**
	 * @brief Format editor-safe colors for the two confirmation prompts.
	 */
	std::string operationPrompt(FileOperation op) {
		const auto colors = getCpMvRmColors();
		std::string green, blue;
		appendText(green, {"\001", colors.prompt_green, "\002"});
		appendText(blue, {"\001", colors.prompt_blue, "\002"});
		std::string text("\n");
		if (op == FileOperation::Remove) {
			appendText(text, {blue, "The selected ", green, "ISO", blue, " will be ", "\001", UI::Palette::Red,
			                  "\002*PERMANENTLY DELETED*", blue, ". Proceed? (y/n): "});
		} else {
			const bool copy = op == FileOperation::Copy;
			appendText(text, {green, "FolderPaths", blue, " ↵ for selected ", green, "ISO", blue, " to be ",
			                  copy ? UI::Palette::Green : UI::Palette::Yellow, copy ? "*COPIED*" : "*MOVED*",
			                  blue, " into, ? for help:\n"});
		}
		appendText(text, {"\001", UI::Palette::BoldReset, "\002"});
		return text;
	}

	/**
	 * @brief Require an explicit affirmative answer, including after paging.
	 */
	bool confirmRemoval(const Entries& entries, const std::string& prompt) {
		reset_custom_keybindingsForRm();
		editorBindKeySequence("\033", exit_handler);
		auto setup = [](bool) {
			restoreLineEditorBuffer();
			editorBindKey('\f', [](int count, int key) {
				clearScreenAndBuffer(count, key);
				editorReplaceLine("");
				editorDone = 1;
				return 0;
			});
		};
		std::size_t page = 0;
		for (;;) {
			EditorKeyBindGuard guard;
			const auto answer = handlePaginatedDisplay(entries, prompt, setup, page, true);
			if (!answer.empty()) {
				return answer == "Y" || answer == "y";
			}
		}
	}
} // namespace

/**
 * @brief Use identical path quoting and prompt colors for validation and creation errors.
 */
static std::string destinationError(std::string_view path, std::string_view prefix, std::string_view suffix) {
	const auto colors = getCpMvRmColors();
	std::string message;
	appendText(message, {colors.error_label, "Error: ", prefix, colors.error_path, "'", path, "'",
	                     colors.error_label, suffix, UI::Palette::PromptBoldAlt});
	return message;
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
static std::string validateDestinationPath(const std::string& path, bool allowMissing = false) {
	auto error = [&](std::string_view prefix, std::string_view suffix) {
		return destinationError(path, prefix, suffix);
	};
	auto denied = [&] { return error("Permission denied accessing path ", "."); };

	if (!path.starts_with('/')) {
		return error("Path ", " must be absolute (start with '/').");
	}
	for (unsigned char c : path) {
		if (std::iscntrl(c)) {
			return error("Control characters in path ", ".");
		}
	}

	posix::Stat pathStat{};
	if (posix::stat(path.c_str(), &pathStat) != 0) {
		const int code = posix::error();
		if (allowMissing && code == posix::kENOENT) {
			return {};
		}
		if (code == posix::kEACCES || code == posix::kEPERM) {
			return denied();
		}
		const auto reason = std::error_code(code, std::generic_category()).message();
		return error("Path ", " cannot be accessed: " + reason + ".");
	}

	if (!posix::isDirectory(pathStat.st_mode)) {
		return error("", " is not a directory.");
	}
	if (posix::access(path.c_str(), posix::kR_OK | posix::kX_OK) != 0) {
		return denied();
	}
	return {};
}

/**
 * @brief Trims leading and trailing horizontal whitespace from a path token in place.
 *
 * @param token Path token string to trim.
 */
static void trimPathToken(std::string& token) {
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
	posix::uid_t uid, posix::gid_t gid) {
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
	posix::uid_t uid, posix::gid_t gid) {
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
 * @brief Validate every token before creating any directories. Only publish
 * the normalized destinations after ownership and access checks succeed.
 */
static std::string prepareDestinations(std::string input, FileOperationOptions& options) {
	const bool overwrite = input.ends_with(" -o");
	if (overwrite) {
		input.resize(input.size() - 3);
	}
	Entries paths;
	std::string_view remaining(input), token;
	while (nextSemicolonPath(remaining, token)) {
		std::string path(token);
		trimPathToken(path);
		if (auto error = validateDestinationPath(path, true); !error.empty()) {
			return error;
		}
		paths.push_back(std::move(path));
	}

	const auto [uid, gid] = invokingOwner();
	std::string normalized;
	for (const auto& path : paths) {
		if (const auto ec = createDestinationDirectories(path, uid, gid); ec) {
			return destinationError(path, "Cannot create destination ", ": " + ec.message() + ".");
		}
		if (auto error = validateDestinationPath(path); !error.empty()) {
			return error;
		}
		if (!normalized.empty()) {
			normalized += ';';
		}
		normalized += path;
	}
	options.destinationInput = std::move(normalized);
	options.overwriteExisting = overwrite;
	return {};
}

/**
 * @brief Keep the current page and recalled history across navigation.
 */
static bool chooseDestination(const Entries& entries, const std::string& prompt, FileOperationOptions& options,
	bool& resetFilter, bool& filterHistory) {
	const bool copy = options.operation == FileOperation::Copy;
	auto setup = [&](bool turning) {
		enable_ctrl_d();
		setupSignalHandlerCancellations();
		restoreLineEditorBuffer();
		editorBindKeySequence("\033", exit_handler);
		if (!copy) {
			resetFilter = true;
		}
		if (!turning) {
			filterHistory = false;
			loadHistory(HistoryKind::FolderPath);
		}
	};

	std::size_t page = 0;
	for (;;) {
		resetLineEditorPagination();
		RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = 1;
		std::string input;
		{
			EditorKeyBindGuard keys;
			EditorStartupHookGuard startup;
			input = handlePaginatedDisplay(entries, prompt, setup, page);
		}
		if (input == "EOF_SIGNAL") {
			return false;
		}
		if (input == "\x1b") {
			resetFilter = false;
			return false;
		}
		if (input == "?") {
			helpSearches(true, false, copy);
			continue;
		}
		if (input.empty()) {
			continue;
		}
		auto error = prepareDestinations(std::move(input), options);
		if (!error.empty()) {
			verboseResults.addInputError(std::move(error));
		} else if (!options.destinationInput.empty()) {
			return true;
		}
	}
}

/**
 * @brief Share selection display and editor cleanup across file operations.
 */
bool promptForFileOperation(FileOperationOptions& options, const std::vector<std::vector<int>>& chunks,
	bool& resetFilter, bool& filterHistory) {
	PendingLineEditorTextClearGuard pending;
	RetainAndRestoreLineEditorBuffer::g_editorPendingText.clear();
	editorCompletionHook = nullptr;
	const auto entries = selectedEntries(options, chunks);
	clearScrollBuffer();
	reset_custom_keybindingsForCpMvWrite2Usb();
	EditorCompletionModeGuard mode;

	const auto prompt = operationPrompt(options.operation);
	bool accepted;
	if (options.operation == FileOperation::Remove) {
		resetLineEditorPagination();
		RetainAndRestoreLineEditorBuffer::g_editorCompletionMode = 1;
		accepted = confirmRemoval(entries, prompt);
		resetFilter = accepted;
	} else {
		accepted = chooseDestination(entries, prompt, options, resetFilter, filterHistory);
		editorClearHistory();
	}
	resetLineEditorPagination();
	return accepted;
}
