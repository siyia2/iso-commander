// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file strings.cppm
 * @brief String assembly and path splitting.
 */

export module isocmd.backend.text.strings;

import std;

export {
	/** @brief Identify the ASCII controls escaped by terminalText before styling. */
	inline constexpr bool isTerminalControl(unsigned char c) noexcept {
		return c < 32 || c == 127;
	}

	/**
	 * @brief Security: 06 — Render ASCII control bytes as visible hexadecimal escapes.
	 *
	 * @param input Unstyled text such as a filename, device label or CLI argument.
	 * @return A display copy with bytes 0x00 through 0x1F and 0x7F escaped.
	 * Other bytes, including UTF-8 multibyte sequences, pass through unchanged.
	 * @note Apply before adding ANSI colors. Keep the original value for
	 * filesystem operations, device selection and persistence.
	 */
	inline std::string terminalText(std::string_view input) {
		constexpr std::string_view hex = "0123456789ABCDEF";
		std::string out;
		out.reserve(input.size());
		for (const unsigned char c : input) {
			if (isTerminalControl(c)) {
				out += "\\x";
				out += hex[c >> 4];
				out += hex[c & 15];
			} else {
				out += static_cast<char>(c);
			}
		}
		return out;
	}

	/**
	 * @brief Append non-aliasing text fragments to an existing display buffer.
	 */
	inline void appendText(std::string& out, std::initializer_list<std::string_view> parts) {
		for (auto part : parts) {
			out.append(part);
		}
	}

	/** @brief Split semicolon-delimited input with getline-compatible empty-field semantics. */
	bool nextSemicolonPath(std::string_view& input, std::string_view& path);

	/**
	 * Path & Component Parsing
	 */

	/**
	 * @brief Splits a full path into its directory and filename components.
	 *
	 * @param path The full input path.
	 * @param location Contextual hint or fallback location.
	 * @return A pair where .first is the Directory and .second is the Filename.
	 */
	std::pair<std::string_view, std::string_view> extractDirectoryAndFilename(std::string_view path, const std::string& location);

	/** @brief View the Linux filename extension without constructing a path or string. */
	inline std::string_view filenameExtension(std::string_view path) {
		const auto dot = path.find_last_of('.');
		if (dot == std::string_view::npos || dot == 0 || path[dot - 1] == '/') {
			return {};
		}
		if (path.find('/', dot) != std::string_view::npos) {
			return {};
		}
		if (path[dot - 1] == '.' && dot + 1 == path.size() &&
			(dot == 1 || path[dot - 2] == '/')) {
			return {};
		}
		return path.substr(dot);
	}

	/** @brief Compare an extension with a lowercase format suffix. */
	inline bool matchesExtension(std::string_view extension, std::string_view suffix) {
		if (extension.size() != suffix.size()) {
			return false;
		}
		for (std::size_t i = 0; i < extension.size(); ++i) {
			const unsigned char c = extension[i];
			if (c != static_cast<unsigned char>(suffix[i]) && std::tolower(c) != suffix[i]) {
				return false;
			}
		}
		return true;
	}

	/**
	 * Content Cleaning & Transformation
	 */

	/**
	 * @brief Removes leading and trailing whitespace from a string.
	 */
	std::string trimWhitespace(const std::string& str);

	/**
	 * @brief Converts bytes to lowercase using the fixed startup LC_CTYPE mapping.
	 */
	void toLowerInPlace(std::string& str);
}
