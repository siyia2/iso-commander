// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.input.indexParsing;

import std;

export extern "C++" {

namespace index_parsing {

	/// Result of strictly parsing a one-based index or range.
	enum class ParseResult { Ok, Malformed, OutOfRange };

	/// Accepts only positive decimal indices without leading zeros.
	ParseResult parseIndex(std::string_view token, int& out);

	/// Parses a single index or an inclusive range, normalizing descending endpoints.
	/// Malformed endpoints take precedence over overflow; list bounds are caller-owned.
	ParseResult parseIndexRange(std::string_view token, int& lo, int& hi);

} // namespace index_parsing

} // extern "C++"
