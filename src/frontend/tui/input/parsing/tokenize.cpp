// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file tokenize.cpp
 * @brief Tokenization of selection input into validated file indices.
 */

module isocmd.frontend.tui.input.parsing.tokenize;

import std;

import isocmd.frontend.tui.input.parsing.indices;
import isocmd.frontend.util.display.themes;
import isocmd.backend.ops.shared.results;
import isocmd.frontend.util.output.verbose;

namespace {
	using InvalidTokens = std::unordered_set<std::string>;

	/**
	 * @brief Emit one diagnostic per nonempty category, preserving token order within the set.
	 */
	void reportInvalid(const SemanticUIColors& colors, const InvalidTokens& tokens,
		std::string_view singular, std::string_view plural) {
		if (tokens.empty()) {
			return;
		}
		std::string message(colors.error);
		message.append(tokens.size() == 1 ? singular : plural).append(": '");
		for (auto it = tokens.begin(); it != tokens.end(); ++it) {
			if (it != tokens.begin()) {
				message += ' ';
			}
			message += *it;
		}
		message.append("'").append(colors.reset);
		verboseResults.addInputError(std::move(message));
	}
} // namespace

/**
 * @brief Parses user input strings into a set of unique file indices.
 * @details Supports individual indices (e.g., "5"), ranges (e.g., "1-10"),
 * and reverse ranges (e.g., "10-1"). Performs extensive validation against
 * the current file list size and handles various formatting errors.
 *
 * - @p input The raw input string from the user.
 * - @p isoFiles The vector of available files to validate indices against.
 * - @p processedIndices Set to store the successfully parsed unique indices.
 */
void tokenizeInput(const std::string& input,
	const std::vector<std::string>& isoFiles,
	std::unordered_set<int>& processedIndices) {
	std::istringstream iss(input);
	std::string token;

	using namespace index_parsing;
	InvalidTokens inputs, indices, ranges;
	while (iss >> token) {
		int lo = 0, hi = 0;
		const auto result = parseIndexRange(token, lo, hi);
		if (result == ParseResult::Ok && static_cast<std::size_t>(hi) <= isoFiles.size()) {
			for (auto i = lo; i < hi; ++i) {
				processedIndices.insert(i);
			}
			processedIndices.insert(hi);
		} else if (token.contains('-')) {
			(result == ParseResult::Malformed ? inputs : ranges).insert(token);
		} else {
			// A numeric single token such as "01" is an invalid index, even when malformed.
			const bool numeric = token.find_first_not_of("0123456789") == std::string::npos;
			(numeric ? indices : inputs).insert(token);
		}
	}

	const auto colors = resolveVerboseTheme();
	reportInvalid(colors, inputs, "Invalid input", "Invalid inputs");
	reportInvalid(colors, indices, "Invalid index", "Invalid indices");
	reportInvalid(colors, ranges, "Invalid range", "Invalid ranges");
}
