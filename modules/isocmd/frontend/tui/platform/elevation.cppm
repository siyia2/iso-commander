// SPDX-License-Identifier: GPL-3.0-or-later

/** @file elevation.cppm
 * @brief One authenticated interactive operation per child process.
 */
export module isocmd.frontend.tui.platform.elevation;

import std;

export namespace elevation {
	/** @brief No unmount completed. Retain the filtered view in the parent. */
	inline constexpr int unchanged = 20;
	using Paths = std::vector<std::string>;

	/** @brief Only selected sources or mount points cross the process boundary. */
	struct Batch {
		Paths paths;
		std::map<std::string, std::string> settings;
	};

	/** @brief Encode a bounded selection without shell or command-line parsing. */
	std::string encode(const Paths& paths);

	/** @brief Check the entire request before any operation can start. */
	std::optional<Batch> decode(std::string_view action, std::string_view payload);

	/** @brief Describe a failed submission. Successful and unchanged batches have no error. */
	std::string_view submissionError(int status, bool parentCancelled);

	/** @brief Wait for the child. False preserves an unchanged unmount filter. */
	bool launch(const std::string& action, const Paths& paths);

	/** @brief Accept sealed input only as root and reconnect the controlling terminal. */
	std::optional<Paths> receive(std::string_view action);
}
