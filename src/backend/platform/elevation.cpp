// SPDX-License-Identifier: GPL-3.0-or-later

/** @file elevation.cpp
 * @brief Resolve the running executable, transfer sealed input and restore terminal access.
 */
module;

#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

module isocmd.backend.platform.elevation;

import std;

namespace elevation::platform {
	namespace {
		constexpr char sudoProgram[] = "/usr/bin/sudo";
		constexpr char installedPath[] = "/usr/bin/isocmd";
		constexpr int seals = F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;

		/** @brief Keep the standard package path for sudo policy. Pin other builds to this process. */
		std::string resolveExecutable() {
			struct stat self{}, target{};
			if (::stat("/proc/self/exe", &self) != 0 || !S_ISREG(self.st_mode)) {
				return {};
			}
			if (::lstat(installedPath, &target) == 0 && S_ISREG(target.st_mode) &&
				target.st_uid == 0 && !(target.st_mode & 0022) &&
				self.st_dev == target.st_dev && self.st_ino == target.st_ino) {
				return installedPath;
			}
			// /proc/self would refer to sudo after spawning. The parent stays alive through waitpid.
			return "/proc/" + std::to_string(::getpid()) + "/exe";
		}

		/** @brief Own a single local descriptor until the spawn or terminal handoff. */
		struct Descriptor {
			int fd;
			explicit Descriptor(int fd) : fd(fd) {}
			Descriptor(const Descriptor&) = delete;
			Descriptor& operator=(const Descriptor&) = delete;
			~Descriptor() {
				if (fd >= 0) {
					::close(fd);
				}
			}
		};

		/** @brief Inherit only the request as stdin. Sudo authenticates on the controlling tty. */
		int invoke(int fd, std::string_view action, std::string program, std::string& prompt) {
			char home[] = "-H", ask[] = "-p", end[] = "--";
			std::string sudoPath(sudoProgram), mode(option), operation(action);
			char* args[] = {sudoPath.data(), home, ask, prompt.data(), end, program.data(),
				mode.data(), operation.data(), nullptr};
			posix_spawn_file_actions_t actions;
			if (::posix_spawn_file_actions_init(&actions) != 0) {
				return -1;
			}
			pid_t child{};
			int error = ::posix_spawn_file_actions_adddup2(&actions, fd, STDIN_FILENO);
			if (!error) {
				error = ::posix_spawn(&child, sudoPath.c_str(), &actions, nullptr, args, environ);
			}
			::posix_spawn_file_actions_destroy(&actions);
			if (error) {
				return -1;
			}
			int status{};
			while (::waitpid(child, &status, 0) < 0) {
				if (errno != EINTR) {
					return -1;
				}
			}
			return submissionStatus(status);
		}
	} // namespace

	int submissionStatus(int status) {
		if (WIFEXITED(status)) {
			return WEXITSTATUS(status);
		}
		return WIFSIGNALED(status) && WTERMSIG(status) == SIGINT ? interrupted : -1;
	}

	Executable::Executable() : path(resolveExecutable()) {}

	std::string Executable::localBuild() const {
		if (path.empty() || path == installedPath) {
			return {};
		}
		std::error_code ec;
		const auto build = std::filesystem::read_symlink("/proc/self/exe", ec);
		return ec ? path : build.string();
	}

	bool sudoAvailable() {
		return ::access(sudoProgram, X_OK) == 0;
	}

	/** @brief Hold an immutable batch across authentication and restore the parent tty. */
	int Executable::submit(std::string_view action, std::string_view data, std::string prompt) const {
		termios saved{};
		if (path.empty() || data.empty() || data.size() > limit ||
			::tcgetattr(STDIN_FILENO, &saved) != 0 || !::isatty(STDOUT_FILENO)) {
			return -1;
		}
		Descriptor input(::memfd_create("isocmd-selection", MFD_ALLOW_SEALING | MFD_CLOEXEC));
		if (input.fd < 0 || ::write(input.fd, data.data(), data.size()) != static_cast<ssize_t>(data.size()) ||
			::fcntl(input.fd, F_ADD_SEALS, seals) != 0 || ::lseek(input.fd, 0, SEEK_SET) != 0) {
			return -1;
		}
		const int result = invoke(input.fd, action, path, prompt);
		::tcsetattr(STDIN_FILENO, TCSANOW, &saved);
		return result;
	}

	std::optional<std::string> readPayload() {
		struct stat info{};
		const int flags = ::fcntl(STDIN_FILENO, F_GET_SEALS);
		if (::geteuid() != 0 || flags < 0 || (flags & seals) != seals ||
			::fstat(STDIN_FILENO, &info) != 0 || info.st_size <= 0 ||
			info.st_size > static_cast<off_t>(limit) || !::isatty(STDOUT_FILENO)) {
			return {};
		}
		std::string data(static_cast<std::size_t>(info.st_size), '\0');
		if (::pread(STDIN_FILENO, data.data(), data.size(), 0) != info.st_size) {
			return {};
		}
		return data;
	}

	/** @brief With redirected stdin sudo may wait for a tty access before foregrounding the job. */
	bool connectTerminal() {
		Descriptor tty(::open("/dev/tty", O_RDWR | O_CLOEXEC | O_NOCTTY));
		if (tty.fd < 0 || ::dup2(tty.fd, STDIN_FILENO) < 0) {
			return false;
		}
		const auto foreground = ::tcgetpgrp(STDIN_FILENO);
		if (foreground > 0 && foreground != ::getpgrp()) {
			::raise(SIGTTIN);
		}
		return ::tcgetpgrp(STDIN_FILENO) == ::getpgrp();
	}
} // namespace elevation::platform
