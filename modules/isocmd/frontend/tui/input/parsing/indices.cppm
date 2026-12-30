// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file indices.cppm
 * @brief Index and range parsing for numbered lists.
 */

export module isocmd.frontend.tui.input.parsing.indices;

import std;

export {
	namespace index_parsing {
		/**
		 * @brief Result of strictly parsing a one-based index or range.
		 */
		enum class ParseResult { Ok, Malformed, OutOfRange };

		/**
		 * @brief Accepts only positive decimal indices without leading zeros.
		 */
		ParseResult parseIndex(std::string_view token, int& out);

		/**
		 * @brief Parses a single index or an inclusive range, normalizing descending endpoints.
		 * Malformed endpoints take precedence over overflow; list bounds are caller-owned.
		 */
		ParseResult parseIndexRange(std::string_view token, int& lo, int& hi);
	} // namespace index_parsing
}
