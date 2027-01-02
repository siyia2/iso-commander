// SPDX-License-Identifier: GPL-3.0-or-later

/** @file elevation.cppm
 * @brief Linux process and terminal handoff for a single privileged batch.
 */
export module isocmd.backend.platform.elevation;

import std;

export namespace elevation::platform {
	/** @brief Private child mode shared by the launcher and startup dispatch. */
	inline constexpr char option[] = "--isocmd-tui-batch-v1";
	/** @brief Allow the full 10 MiB database plus framing and preferences. */
	inline constexpr std::size_t limit = 16 * 1024 * 1024;

	/** @brief A confirmed SIGINT termination, distinct from every normal exit code. */
	inline constexpr int interrupted = -2;

	/** @brief Translate a completed waitpid status into a submission result. */
	int submissionStatus(int status);

	/** @brief Resolve only the running executable for the duration of one request. */
	class Executable {
	public:
		Executable();
		const std::string path;

		/** @brief Return the local build label, or an empty string for the installed package. */
		std::string localBuild() const;

		/** @brief Run sudo once with sealed input. Return the exit code, interrupted on SIGINT, or -1 on other failures. */
		int submit(std::string_view action, std::string_view data, std::string prompt) const;
	};

	/** @brief Check the fixed sudo path without consulting the user's PATH. */
	bool sudoAvailable();

	/** @brief Read bounded, sealed standard input only in a privileged child. */
	std::optional<std::string> readPayload();

	/** @brief Restore interactive input after the caller validates the payload. */
	bool connectTerminal();
} // namespace elevation::platform
