// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file stringManipulation.cpp
 * @brief Path transformations and string formatting for displayed entries.
 */

module isocmd.util.stringManipulation;

import std;
import isocmd.infra.stringCaches;
import isocmd.ui.display.listDisplayState;

/**
 * @brief Converts a string to lowercase in-place.
 *
 * @param str The string to modify.
 */
void toLowerInPlace(std::string& str) {

	// LC_CTYPE is selected at startup before worker threads are created and
	// stays fixed for the lifetime of the application. Lazy initialization
	// also supports the standalone unit runner's default C locale.
	static const auto lower = [] {
		std::array<unsigned char, 256> table{};
		for (std::size_t i = 0; i < table.size(); ++i)
			table[i] = static_cast<unsigned char>(std::tolower(static_cast<int>(i)));
		return table;
	}();

	for (char& c : str)
		c = static_cast<char>(lower[static_cast<unsigned char>(c)]);

}

/**
 * @brief Checks whether the full path should be displayed based on the UI location and global
 * configuration flags.
 *
 * @param location A string key representing the specific UI context.
 * @return true if the full path should be displayed without shortening, false otherwise.
 */
static bool shouldShowFullPath(const std::string& location) {

	return (displayConfig::toggleFullListMount && location == "mount") ||
		(displayConfig::toggleFullListCpMvRm && location == "cp_mv_rm") ||
		(displayConfig::toggleFullListConvert2iso && location == "convert2iso") ||
		(displayConfig::toggleFullListWrite2usb && location == "write2usb");

}

/**
 * @brief Shortens a directory path by truncating individual path components.
 *
 * @details Iterates through each component of the directory path and truncates it
 *          at a maximum length of 16 characters or at the first special character
 *          (' ', '-', '_', '.'), while preserving hidden files/directories.
 *
 * @param originalDir The original directory path string_view to shorten.
 * @return std::string The processed and shortened directory string.
 */
static std::string shortenDirectory(std::string_view originalDir) {

	std::string processedDir;
	processedDir.reserve(originalDir.size());

	while (!originalDir.empty()) {
		const auto slash = originalDir.find('/');
		const auto component = originalDir.substr(0, slash).substr(0, 16);
		// Preserve a leading delimiter on multi-character names.
		std::size_t length = component.size() > 1 ? 1 : 0;
		for (; length < component.size(); ++length) {
			const char c = component[length];
			if (c == ' ' || c == '-' || c == '_' || c == '.') break;
		}
		processedDir.append(component.substr(0, length));
		if (slash == std::string_view::npos) break;
		processedDir.push_back('/');
		originalDir.remove_prefix(slash + 1);
	}

	return processedDir;

}

/**
 * @brief Decomposes a file path into a directory and filename, applying shortening logic to the
 * directory.
 *
 * @details This function separates the filename from the directory path. Depending on the 'location'
 *          and global configuration, the directory path is either returned as-is or processed through a
 *          "shortening" algorithm that truncates path components at special characters or a maximum length.
 *
 *          To optimize performance and avoid redundant string manipulations, the results of shortened
 *          directories are stored in a global cache (GlobalCaches::transformationCache).
 *
 * - @p path The full input path to process.
 * - @p location A string key used to check if full-path display is toggled for specific UI contexts.
 * @return A pair of string_views:
 *         - first: The processed (shortened or original) directory.
 *         - second: The original filename.
 *
 * @note The directory string_view points to memory owned either by the input 'path' (if unshortened)
 *       or the 'GlobalCaches::transformationCache' (if shortened).
 */
std::pair<std::string_view, std::string_view> extractDirectoryAndFilename(std::string_view path, const std::string& location) {

	const auto lastSlashPos = path.find_last_of('/');

	if (lastSlashPos == std::string_view::npos) return {"", path};
	const auto filename = path.substr(lastSlashPos + 1);
	const std::string_view originalDir = path.substr(0, lastSlashPos);

	// 2. Check for "Full Path" flags (no processing needed)
	if (shouldShowFullPath(location)) return {originalDir, filename};

	// 3. Fast-Path: Transparent Cache Lookup
	if (auto it = GlobalCaches::transformationCache.find(originalDir);
		it != GlobalCaches::transformationCache.end()) {
		return {std::string_view(it->second), filename};
	}

	// 4. Slow-Path: Process and Shorten (Executes once per unique directory)
	std::string processedDir = shortenDirectory(originalDir);

	// 5. Store result in cache and return a view of it
	auto [it, inserted] = GlobalCaches::transformationCache.emplace(
		std::string(originalDir),
		std::move(processedDir)
	);

	return {std::string_view(it->second), filename};

}

/**
 * @brief Parses a complex mount point name into structural components.
 * @details Expected format: "directoryISOs/filename~hash".
 * Used primarily for unmount displays to style different parts of the path.
 *
 * @param dir The directory string view to parse.
 * @return A tuple of {DirectoryISOs/Part, FilenamePart, ~HashPart}.
 */
std::tuple<std::string_view, std::string_view, std::string_view> parseMountPointComponents(std::string_view dir) {

	static constexpr std::string_view kDelim = "ISOs/";

	auto& cache = GlobalCaches::cachedParsesForUmount;
	if (auto it = cache.find(dir); it != cache.end()) return it->second;

	const auto delimiter = dir.find(kDelim);
	const auto start = delimiter == dir.npos ? dir.size() : delimiter + kDelim.size();
	const auto tilde = dir.find_last_of('~');
	const auto split = tilde == dir.npos || tilde < start ? dir.size() : tilde;
	auto [it, inserted] = cache.try_emplace(std::string(dir), dir.substr(0, start),
	                                      dir.substr(start, split - start), dir.substr(split));
	return it->second;

}

/**
 * @brief Cleans up a string by trimming edges and collapsing spaces around semicolons.
 * @return A cleaned version of the string.
 */
std::string trimWhitespace(const std::string& str) {

	std::size_t first = str.find_first_not_of(" \t\n\r\f\v");
	if (first == std::string::npos) return "";
	std::size_t last = str.find_last_not_of(" \t\n\r\f\v");

	const auto trimmed = std::string_view(str).substr(first, last - first + 1);
	std::string result;
	result.reserve(trimmed.size());
	for (std::size_t i = 0; i < trimmed.size(); ++i) {
		if (trimmed[i] == ' ' && ((i && trimmed[i - 1] == ';') ||
		    (i + 1 < trimmed.size() && trimmed[i + 1] == ';'))) continue;
		result += trimmed[i];
	}

	return result;

}

/** @brief Preserve interior empty fields but omit a final empty field. */
bool nextSemicolonPath(std::string_view& input, std::string_view& path) {
	if (input.empty()) return false;
	const auto end = input.find(';');
	path = input.substr(0, end);
	input.remove_prefix(end == std::string_view::npos ? input.size() : end + 1);
	return true;
}
