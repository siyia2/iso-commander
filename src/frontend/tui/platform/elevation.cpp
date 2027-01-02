// SPDX-License-Identifier: GPL-3.0-or-later

/** @file elevation.cpp
 * @brief Interactive selection validation, settings transfer and elevation prompts.
 */
module isocmd.frontend.tui.platform.elevation;

import std;
import isocmd.backend.platform.elevation;
import isocmd.backend.infra.cancellation;
import isocmd.backend.ops.shared.results;
import isocmd.backend.text.strings;
import isocmd.backend.config.settings;
import isocmd.backend.config.display;
import isocmd.frontend.util.display.appearance;
import isocmd.frontend.util.display.themes;
import isocmd.frontend.util.prompts.pause;
import isocmd.frontend.util.terminal.size;
import isocmd.frontend.util.terminal.textWidth;
import isocmd.frontend.util.output.verbose;

namespace elevation {
	namespace {
		/**
		 * @brief Ordered settings shared by the parent and the elevated child.
		 * @details The payload contains values only. Both encode() and decode() must
		 * visit these keys in the same order. All remaining fields are selected paths.
		 */
		constexpr const char* keys[] = {
			"base", "theme", "skin", "combined_thread_cap", "thread_cap_for_mount",
			"thread_cap_for_umount", "checksum_verification", "buffered_writes",
			"filenames_only", "mount_list", "umount_list", "write2usb_list"
		};

		/**
		 * @brief Resolve the value the elevated operation should use for one setting.
		 * @details The @c * and @c ~ commands can change the current view without updating
		 * the configuration cache. Read those four display settings from the live
		 * toggles and use the cache for the remaining settings.
		 * @param key Setting from the ordered batch schema.
		 * @return The active value, the schema default on a cache miss, or an empty
		 * string if neither is available.
		 */
		std::string preference(std::string_view key) {
			if (key == "filenames_only") {
				return toggleNamesOnly ? "on" : "off";
			}
			if (key == "mount_list") {
				return toggleFullListMount ? "full" : "compact";
			}
			if (key == "umount_list") {
				return toggleFullListUmount ? "full" : "compact";
			}
			if (key == "write2usb_list") {
				return toggleFullListWrite2usb ? "full" : "compact";
			}
			const auto& values = ConfigCache::values();
			const auto it = values.find(std::string(key));
			if (it != values.end()) {
				return it->second;
			}
			const auto* entry = findConfigEntry(key);
			return entry ? entry->defaultValue : std::string{};
		}

		/**
		 * @brief Consume one NUL-terminated field without copying its contents.
		 * @param[in,out] data Unread payload. Advances past the first NUL, or stays
		 * unchanged when no delimiter is present.
		 * @return A view into the original buffer, empty for an empty or missing field.
		 */
		std::string_view take(std::string_view& data) {
			const auto end = data.find('\0');
			if (end == data.npos) {
				return {};
			}
			const auto field = data.substr(0, end);
			data.remove_prefix(end + 1);
			return field;
		}

		/**
		 * @brief Check the spelling of a single operand for the requested action.
		 * @details Mount and Write2USB accept absolute ISO paths. Unmount accepts
		 * only direct children of @c /mnt/ISOs and excludes the dot entries.
		 * This check performs no filesystem access. receive() separately checks
		 * the selected unmount directories before dispatch.
		 * @return False for an unknown action or an invalid path.
		 */
		bool allowed(std::string_view action, std::string_view path) {
			if (!path.starts_with('/') || path.size() >= 4096) {
				return false;
			}
			if (action == "umount") {
				constexpr std::string_view prefix = "/mnt/ISOs/";
				if (!path.starts_with(prefix)) {
					return false;
				}
				const auto name = path.substr(prefix.size());
				return !name.empty() && name != "." && name != ".." && !name.contains('/');
			}
			if (action != "mount" && action != "write2usb") {
				return false;
			}
			return matchesExtension(filenameExtension(path), ".iso");
		}
	} // namespace

	/**
	 * @brief Serialize the active settings followed by the selected paths.
	 * @details Each field ends with a NUL so spaces, quotes and newlines in
	 * filenames survive the handoff. The action travels separately. The child
	 * validates the settings and action-specific path rules in decode().
	 * @param paths Selection resolved by the parent before elevation.
	 * @return The payload, or an empty string if a setting cannot be encoded,
	 * a field contains a NUL, or the request would exceed the size limit.
	 */
	std::string encode(const Paths& paths) {
		std::string data;
		for (const auto key : keys) {
			const auto value = preference(key);
			if (value.empty() || value.size() > 64 || value.contains('\0')) {
				return {};
			}
			data.append(value).push_back('\0');
		}
		for (const auto& path : paths) {
			if (path.contains('\0') || path.size() >= platform::limit - data.size()) {
				return {};
			}
			data.append(path).push_back('\0');
		}
		return data;
	}

	/**
	 * @brief Validate a complete batch before applying any child settings.
	 * @details Check framing and size, validate each setting against its schema
	 * entry, then check every path against the action. A single invalid field
	 * rejects the entire batch. Returned strings own their storage.
	 * @param action Requested operation (@c mount, @c umount or @c write2usb).
	 * @param data NUL-delimited settings and paths produced by encode().
	 * @return A batch with at least one path, or @c std::nullopt on rejection.
	 */
	std::optional<Batch> decode(std::string_view action, std::string_view data) {
		if (data.empty() || data.size() > platform::limit || data.back() != '\0') {
			return {};
		}
		Batch batch;
		for (const auto key : keys) {
			const auto value = take(data);
			const auto* entry = findConfigEntry(key);
			if (!entry || value.size() > 64 || !entry->validate(std::string(value))) {
				return {};
			}
			batch.settings.emplace(key, value);
		}
		if (data.empty()) {
			return {};
		}
		while (!data.empty()) {
			const auto path = take(data);
			if (!allowed(action, path)) {
				return {};
			}
			batch.paths.emplace_back(path);
		}
		return batch;
	}

	namespace {
		/**
		 * @brief Verify the unmount directories accepted by decode().
		 * @details Each path must still name a directory and match its canonical
		 * spelling. This check neither establishes mount status nor pins a directory.
		 * @return False if any lookup fails or a path resolves elsewhere.
		 */
		bool managedDirectories(const Paths& paths) {
			for (const auto& path : paths) {
				std::error_code ec;
				if (std::filesystem::canonical(path, ec) != path || ec ||
					!std::filesystem::is_directory(path, ec)) {
					return false;
				}
			}
			return true;
		}

		/**
		 * @brief Build the custom prompt passed to sudo with @c -p.
		 * @details Keeping the notice inside the prompt leaves cached authorization
		 * silent. Sudo emits the same prompt on every attempt. On a dedicated
		 * screen, clear the old frame and scrollback but spare the preceding
		 * row for sudo's retry diagnostic. If the screen has shrunk, the new
		 * prompt may occupy that row. Preserve selection errors separately
		 * by restoring the cursor saved below them. Spacing is fixed at launch.
		 * Escape literal percent signs before sudo expands the build path.
		 * Leave the failure color active for sudo's retry and error messages.
		 * Reset it on the next prompt, in the child or when control returns.
		 * @param localBuild Executable label, empty for the installed program.
		 * @param action Operation displayed to the user.
		 * @param count Number of selected paths in this batch.
		 * @param afterErrors Restore the cursor saved after selection diagnostics.
		 */
		std::string passwordPrompt(std::string_view localBuild, std::string_view action,
			std::size_t count, bool afterErrors) {
			std::string prompt(UI::Palette::Reset);
			if (afterErrors) {
				prompt += "\033[u";
			} else {
				// Clear below the cursor and above the retry row, then redraw from home.
				prompt += "\033[3J\033[J\033[2F\033[1J\033[2K\033[H";
			}
			const auto size = terminalSize();
			const auto rows = [&](std::size_t width) {
				return size.cols ? 1 + (width - 1) / size.cols : std::size_t{1};
			};
			constexpr std::string_view localLabel = "Local build: ";
			constexpr std::string_view operationLabel = "Root access required for ";
			const auto suffix = " (" + std::to_string(count) + ")";
			const auto build = terminalText(localBuild);
			const auto buildRows = build.empty() ? 0 : rows(utf8Cols(build) + localLabel.size());
			// Reserve the password field, a retry diagnostic and its trailing newline.
			const auto required = buildRows + rows(operationLabel.size() + action.size() + suffix.size()) + 3;
			if (!size.known() || size.rows >= required + 2) {
				prompt += "\033[2K\n";
			}
			prompt += color;
			if (!build.empty()) {
				prompt += localLabel;
				// Sudo expands percent escapes in -p, including those in literal filenames.
				for (char ch : build) {
					if (ch == '%') {
						prompt += '%';
					}
					prompt += ch;
				}
				prompt += "\033[K\n";
			}
			appendText(prompt, {operationLabel, getOperationColor(action), action, color, suffix, "\033[K\n"});
			if (!size.known() || size.rows > required) {
				prompt += "\033[2K\n";
			}
			appendText(prompt, {"\033[2K[sudo] password for %p: ", UI::Palette::Reset, getTheme().failure});
			return prompt;
		}
	} // namespace

	/**
	 * @brief Map a submission result to the message shown by the parent.
	 * @param status Exit code or platform result returned by the launcher.
	 * @param parentCancelled Whether the parent observed a cancellation request.
	 * @details A SIGINT termination indicates cancellation directly. Normal exits
	 * 1 and 130 are ambiguous, so classify them as cancellation only when the
	 * parent also observed an interrupt.
	 * @return An empty view for normal completion or @c unchanged, otherwise
	 * a cancellation or failure message.
	 */
	std::string_view submissionError(int status, bool parentCancelled) {
		if (status == 0 || status == unchanged) {
			return {};
		}
		// sudo can handle SIGINT and return a normal error code instead of dying by signal.
		if (status == platform::interrupted || (parentCancelled && (status == 1 || status == 130))) {
			return "privilege elevation cancelled";
		}
		return "privileged operation failed";
	}

	/**
	 * @brief Submit one interactive batch and wait for the elevated workflow.
	 * @details Report pending selection errors first. Resolve the executable and
	 * check sudo availability before submitting the request. On failure, show
	 * the diagnostic until the user returns to the menu. Never retry a batch.
	 * @param action Privileged operation chosen in the interactive menu.
	 * @param paths Selected ISO files or managed unmount directories.
	 * @retval true The child exited normally with status zero. Individual items
	 * may still have failed and are reported by the child.
	 * @retval false The batch failed, was cancelled or completed no unmounts.
	 * The unmount caller uses this result to retain the current filter.
	 */
	bool launch(const std::string& action, const Paths& paths) {
		const bool afterErrors = !verboseResults.view().uniqueErrorTokenMessages.empty();
		displayErrors();
		const platform::Executable program;
		std::string_view error;
		if (program.path.empty()) {
			error = "cannot resolve /proc/self/exe";
		} else if (!platform::sudoAvailable()) {
			error = "sudo unavailable";
		} else {
			if (afterErrors) {
				std::cout << "\033[s";
			}
			std::cout << std::flush;
			const int status = program.submit(action, encode(paths),
				passwordPrompt(program.localBuild(), action, paths.size(), afterErrors));
			std::cout << UI::Palette::Reset << std::flush;
			error = submissionError(status, GlobalState::g_operationCancelled.load());
			if (error.empty()) {
				return status == 0;
			}
		}
		std::cout << '\n' << getTheme().failure << "[✗] " << getOperationColor(action) << action
			<< color << ": " << error << UI::Palette::Reset << '\n';
		pressEnterToReturnPreservingOutput();
		return false;
	}

	/**
	 * @brief Prepare the elevated child to process the selected paths.
	 * @details Read the sealed request, validate it and reconnect terminal input.
	 * For unmount, also verify the selected directories. Only then restore the
	 * live display toggles, apply appearance and thread settings, and populate
	 * the child configuration cache without loading a configuration file.
	 * @param action Operation supplied separately by the launcher.
	 * @return The validated selection, or @c std::nullopt if the handoff fails
	 * or the request is rejected.
	 */
	std::optional<Paths> receive(std::string_view action) {
		const auto data = platform::readPayload();
		if (!data) {
			return {};
		}
		// Clear the prompt style only after confirming a privileged terminal handoff.
		std::cout << UI::Palette::Reset << std::flush;
		auto batch = decode(action, *data);
		if (!batch || !platform::connectTerminal() || (action == "umount" && !managedDirectories(batch->paths))) {
			return {};
		}
		auto& settings = batch->settings;
		toggleNamesOnly = settings.at("filenames_only") == "on";
		toggleFullListMount = settings.at("mount_list") == "full";
		toggleFullListUmount = settings.at("umount_list") == "full";
		toggleFullListWrite2usb = settings.at("write2usb_list") == "full";
		applyAppearanceSettings(settings);
		applyThreadCapsAndHistoryLimits(settings, false);
		ConfigCache::replace("", std::move(settings));
		return std::move(batch->paths);
	}
} // namespace elevation
