// SPDX-License-Identifier: GPL-3.0-or-later

/** @file elevation.cpp
 * @brief Interactive selection validation, settings transfer and elevation prompts.
 */
module isocmd.frontend.tui.platform.elevation;

import std;
import isocmd.backend.platform.elevation;
import isocmd.backend.infra.cancellation;
import isocmd.backend.text.strings;
import isocmd.backend.config.settings;
import isocmd.backend.config.display;
import isocmd.frontend.util.display.appearance;
import isocmd.frontend.util.display.themes;
import isocmd.frontend.util.prompts.pause;
import isocmd.frontend.util.output.verbose;

namespace elevation {
	namespace {
		constexpr const char* keys[] = {
			"base", "theme", "skin", "combined_thread_cap", "thread_cap_for_mount",
			"thread_cap_for_umount", "checksum_verification", "buffered_writes",
			"filenames_only", "mount_list", "umount_list", "write2usb_list"
		};

		/** @brief Match the current view, including temporary display toggles. */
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

		/** @brief NUL separators preserve spaces, quotes and newlines in filenames. */
		std::string_view take(std::string_view& data) {
			const auto end = data.find('\0');
			if (end == data.npos) {
				return {};
			}
			const auto field = data.substr(0, end);
			data.remove_prefix(end + 1);
			return field;
		}

		/** @brief Reject non-ISO operands and unmounts outside the managed directory. */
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
		/** @brief Reject stale, aliased or redirected mount points before dispatch. */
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

		/** @brief Let sudo display the notice only when it actually prompts for a password. */
		std::string passwordPrompt(std::string_view localBuild, std::string_view action, std::size_t count) {
			std::string prompt("\n");
			prompt += color;
			if (!localBuild.empty()) {
				prompt += "Local build: ";
				// Sudo expands percent escapes in -p, including those in literal filenames.
				for (char ch : terminalText(localBuild)) {
					if (ch == '%') {
						prompt += '%';
					}
					prompt += ch;
				}
				prompt += '\n';
			}
			appendText(prompt, {"Root access required for ", getOperationColor(action), action, color,
				" (", std::to_string(count), ")", UI::Palette::Reset, "\n\n[sudo] password for %p: "});
			return prompt;
		}
	} // namespace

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

	bool launch(const std::string& action, const Paths& paths) {
		displayErrors();
		const platform::Executable program;
		std::string_view error;
		if (program.path.empty()) {
			error = "cannot resolve /proc/self/exe";
		} else if (!platform::sudoAvailable()) {
			error = "sudo unavailable";
		} else {
			std::cout << std::flush;
			const int status = program.submit(action, encode(paths),
				passwordPrompt(program.localBuild(), action, paths.size()));
			error = submissionError(status, GlobalState::g_operationCancelled.load());
			if (error.empty()) {
				return status == 0;
			}
		}
		pressEnterToReturnWithRepaint([&] {
			std::cout << '\n' << getTheme().failure << "[✗] " << getOperationColor(action) << action
				<< color << ": " << error
				<< UI::Palette::Reset << '\n';
		});
		return false;
	}

	std::optional<Paths> receive(std::string_view action) {
		const auto data = platform::readPayload();
		if (!data) {
			return {};
		}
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
