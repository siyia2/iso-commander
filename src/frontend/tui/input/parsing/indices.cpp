// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file indices.cpp
 * @brief Parsing and validation of numbered selections and ranges.
 */

module isocmd.frontend.tui.input.parsing.indices;

import std;

namespace index_parsing {
	/**
	 * @brief Strictly parses a positive decimal index.
	 * @details Accepts digits only: no sign, no whitespace, no leading zero, no
	 * trailing garbage, non-empty. Unlike std::stoi, "5abc" is rejected rather
	 * than parsed as 5. Does not throw.
	 * @param s   The text to parse.
	 * @param out Receives the value when the result is Ok.
	 * @return Ok, Malformed (bad format), or OutOfRange (too large for int).
	 */
	ParseResult parseIndex(std::string_view s, int& out) {
		if (s.empty() || s.front() == '0') {
			return ParseResult::Malformed;
		}

		for (unsigned char c : s) {
			if (!std::isdigit(c)) {
				return ParseResult::Malformed;
			}
		}

		auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), out);

		if (ec == std::errc::result_out_of_range) {
			return ParseResult::OutOfRange;
		}

		return ec == std::errc{} && ptr == s.data() + s.size() ? ParseResult::Ok : ParseResult::Malformed;
	}

	/**
	 * @brief Parse the two endpoints of a selection range and validate their bounds.
	 */
	ParseResult parseIndexRange(std::string_view token, int& lo, int& hi) {
		const auto dash = token.find('-');
		if (dash == std::string_view::npos) {
			const auto result = parseIndex(token, lo);
			if (result == ParseResult::Ok) {
				hi = lo;
			}
			return result;
		}

		if (token.find('-', dash + 1) != std::string_view::npos) {
			return ParseResult::Malformed;
		}

		const auto a = parseIndex(token.substr(0, dash), lo);
		const auto b = parseIndex(token.substr(dash + 1), hi);
		if (a == ParseResult::Malformed || b == ParseResult::Malformed) {
			return ParseResult::Malformed;
		}
		if (a == ParseResult::OutOfRange || b == ParseResult::OutOfRange) {
			return ParseResult::OutOfRange;
		}
		if (lo > hi) {
			std::swap(lo, hi);
		}
		return ParseResult::Ok;
	}
} // namespace index_parsing
