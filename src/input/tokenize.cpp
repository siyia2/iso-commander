// SPDX-License-Identifier: GPL-3.0-or-later

module isocmd.input.tokenize;

import std;

import isocmd.input.indexParsing;
import isocmd.ui.display.themes;
import isocmd.ui.info.verbose;

namespace {

	/**
	 * @brief Validates if a string consists entirely of decimal digits.
	 * @details Used to route a token to the single-index path (as opposed to
	 * treating it as garbage). Leading zeros and overflow are still digits-only
	 * and are rejected later by parseIndex.
	 * @param str The string to check.
	 * @return True if the string is non-empty and all characters are digits.
	 */
	bool isNumeric(const std::string& str) {

		return !str.empty() && std::all_of(str.begin(), str.end(), [](unsigned char c) {

			return std::isdigit(c);

		});

	}

	using index_parsing::ParseResult;
	using index_parsing::parseIndex;

	/**
	 * @brief Parses and validates a range token (e.g., "1-10", "10-1") and updates processed indices or error collections.
	 *
	 * @param token The raw range token string.
	 * @param isoFiles The vector of available files for size validation.
	 * @param processedIndices Set of successfully parsed unique indices.
	 * @param invalidInputs Set storing malformed or structurally invalid tokens.
	 * @param invalidRanges Set storing range tokens that exceed file bounds or are out of range.
	 */
	void processRangeToken(const std::string& token,
	                       const std::vector<std::string>& isoFiles,
	                       std::unordered_set<int>& processedIndices,
	                       std::unordered_set<std::string>& invalidInputs,
	                       std::unordered_set<std::string>& invalidRanges) {

		int lo = 0, hi = 0;
		const auto result = index_parsing::parseIndexRange(token, lo, hi);

		// "5abc-3", "1-2x", "+5-3", "-5", "5-", "0-3"
		if (result == ParseResult::Malformed) {
			invalidInputs.insert(token);
			return;
		}

		// "1-99999999999", or "1-5000" when only 100 files exist
		if (result == ParseResult::OutOfRange ||
		    static_cast<std::size_t>(lo) > isoFiles.size() ||
		    static_cast<std::size_t>(hi) > isoFiles.size()) {
			invalidRanges.insert(token);
			return;
		}

		// The parser guarantees positive, normalized endpoints.
		for (int i = lo; i <= hi; ++i) {
			processedIndices.insert(i);
		}

	}

	/**
	 * @brief Parses and validates a single numeric index token and updates processed indices or error collections.
	 *
	 * @details The token is expected to be digits-only (see isNumeric), so any
	 * parseIndex failure (leading zero, overflow) is reported as an invalid index.
	 *
	 * @param token The raw numeric token string.
	 * @param isoFiles The vector of available files for size validation.
	 * @param processedIndices Set of successfully parsed unique indices.
	 * @param invalidIndices Set storing indices that are out of bounds, lead with zero, or overflow int.
	 */
	void processSingleToken(const std::string& token,
	                        const std::vector<std::string>& isoFiles,
	                        std::unordered_set<int>& processedIndices,
	                        std::unordered_set<std::string>& invalidIndices) {

		int num = 0;

		if (parseIndex(token, num) == ParseResult::Ok &&
		    static_cast<std::size_t>(num) <= isoFiles.size()) {
			processedIndices.insert(num);
		} else {
			invalidIndices.insert(token);
		}

	}

	/**
	 * @brief Formats an error category collection with appropriate pluralization and ANSI colors.
	 *
	 * @param sc The semantic UI color theme configuration.
	 * @param color The ANSI color code string.
	 * @param singular The singular label for the error category.
	 * @param plural The plural label for the error category.
	 * @param container The container of error token strings.
	 * @return std::string The formatted, colorized error message string.
	 */
	std::string formatCategory(const SemanticUIColors& sc,
	                           std::string_view color,
	                           std::string_view singular,
	                           std::string_view plural,
	                           const std::unordered_set<std::string>& container) {

		if (container.empty()) return std::string();

		std::ostringstream oss;
		oss << color << (container.size() > 1 ? plural : singular) << ": '";

		bool first = true;

		for (const auto& item : container) {
			if (!first) oss << " ";
			oss << item;
			first = false;
		}

		oss << "'" << sc.reset;
		return oss.str();

	}

} // namespace

/**
 * @brief Parses user input strings into a set of unique file indices.
 * @details Supports individual indices (e.g., "5"), ranges (e.g., "1-10"),
 * and reverse ranges (e.g., "10-1"). Performs extensive validation against
 * the current file list size and handles various formatting errors.
 *
 * @param input The raw input string from the user.
 * @param isoFiles The vector of available files to validate indices against.
 * @param processedIndices Set to store the successfully parsed unique indices.
 */
void tokenizeInput(const std::string& input,
                   const std::vector<std::string>& isoFiles,
                   std::unordered_set<int>& processedIndices) {

	std::istringstream iss(input);
	std::string token;

	// Categorize errors to provide specific feedback
	std::unordered_set<std::string> invalidInputs;
	std::unordered_set<std::string> invalidIndices;
	std::unordered_set<std::string> invalidRanges;

	while (iss >> token) {
		std::size_t dashPos = token.find('-');

		if (dashPos != std::string::npos) {
			processRangeToken(token, isoFiles, processedIndices,
			                  invalidInputs, invalidRanges);
		} else if (isNumeric(token)) {
			processSingleToken(token, isoFiles, processedIndices, invalidIndices);
		} else {
			invalidInputs.insert(token);
		}
	}

	SemanticUIColors sc = resolveVerboseTheme();

	std::string errInputMsg = formatCategory(
	    sc, sc.error, "Invalid input", "Invalid inputs", invalidInputs);

	if (!errInputMsg.empty()) {
		verboseSets.uniqueErrorTokenMessages.insert(errInputMsg);
	}

	std::string errIndexMsg = formatCategory(
	    sc, sc.error, "Invalid index", "Invalid indices", invalidIndices);

	if (!errIndexMsg.empty()) {
		verboseSets.uniqueErrorTokenMessages.insert(errIndexMsg);
	}

	std::string errRangeMsg = formatCategory(
	    sc, sc.error, "Invalid range", "Invalid ranges", invalidRanges);

	if (!errRangeMsg.empty()) {
		verboseSets.uniqueErrorTokenMessages.insert(errRangeMsg);
	}

}
