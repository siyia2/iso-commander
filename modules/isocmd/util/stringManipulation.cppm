// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file stringManipulation.cppm
 * @brief String assembly, path splitting and mount point parsing.
 */

export module isocmd.util.stringManipulation;

import std;

export {

	/**
	 * @brief Append non-aliasing text fragments to an existing display buffer.
	 */
	inline void appendText(std::string& out, std::initializer_list<std::string_view> parts) {
		for (auto part : parts)
			out.append(part);
	}

	/** @brief Split semicolon-delimited input with getline-compatible empty-field semantics. */
	bool nextSemicolonPath(std::string_view& input, std::string_view& path);

	// --- Path & Component Parsing ---

	/**
	 * @brief Splits a full path into its directory and filename components.
	 *
	 * @param path The full input path.
	 * @param location Contextual hint or fallback location.
	 * @return A pair where .first is the Directory and .second is the Filename.
	 */
	std::pair<std::string_view, std::string_view> extractDirectoryAndFilename(std::string_view path, const std::string& location);

	/**
	 * @brief Parses a mount point string into its constituent parts.
	 * @return A tuple containing (Device, MountPoint, FilesystemType).
	 */
	std::tuple<std::string_view, std::string_view, std::string_view> parseMountPointComponents(std::string_view dir);

	// --- Content Cleaning & Transformation ---

	/**
	 * @brief Removes leading and trailing whitespace from a string.
	 */
	std::string trimWhitespace(const std::string& str);

	/**
	 * @brief Converts bytes to lowercase using the fixed startup LC_CTYPE mapping.
	 */
	void toLowerInPlace(std::string& str);

}
