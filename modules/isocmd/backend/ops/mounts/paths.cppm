// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file paths.cppm
 * @brief Structured mount and unmount outcomes and mount-point parsing.
 */

export module isocmd.backend.ops.mounts.paths;

import std;

export {
	/** @brief Derive the deterministic mount point for an image path. */
	std::string buildMountPoint(const std::string& isoFile);

	/** @brief Parse a mount point into directory prefix, filename and hash suffix. */
	std::tuple<std::string_view, std::string_view, std::string_view> parseMountPointComponents(std::string_view dir);


	/**
	 * @brief Outcome category of one mount result.
	 */
	enum class MountRecKind : std::uint8_t { Completed, Skipped, Failed, ContextFailed };

	/**
	 * @brief Compact result of one mount attempt.
	 *
	 * Mount results used to be stored as fully formatted, colour-coded lines (about
	 * 300 bytes each). A record keeps only what is needed to rebuild the line:
	 * the image path and a code. The mount point is derived from the path, so it is
	 * not stored. The line is formatted only when it is printed
	 * (see forEachMountLine()).
	 *
	 * @c code is a pointer to a string with static storage duration: the failure
	 * reason for Failed records, the filesystem type for Completed records
	 * (interned), and unused for Skipped records. ContextFailed is a batch-level
	 * failure with no image path or code.
	 */
	struct MountRecord {
		std::string  isoPath;
		const char*  code = nullptr;
		MountRecKind kind = MountRecKind::Completed;
	};

	/**
	 * @brief Compact result of one unmount attempt (same idea as MountRecord).
	 *
	 * @c messageKey is one of the string literals "success", "error", "cancel",
	 * "root_error"; the line is built from it and @c mountPoint when printed.
	 */
	struct UmountRecord {
		std::string mountPoint;
		const char* messageKey = nullptr;
		bool        completed  = false;
	};
}
