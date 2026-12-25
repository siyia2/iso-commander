// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file filterQuery.cppm
 * @brief Filter terms, query groups and candidate matching interfaces.
 */

export module isocmd.common.filter.backend.filterQuery;

import std;

export {
	/**
	 * @brief One search term, optionally negated with a leading unescaped '!'.
	 *
	 * Matching is case-sensitive if the term contains an uppercase letter;
	 * otherwise the lowercase term is compared with lowercase candidate text.
	 * Negation requires the term to be absent. Stored text excludes the '!'.
	 */
	struct QueryToken {
		/**
		 * @brief Term text as typed (escapes resolved, '!' prefix removed).
		 */
		std::string original;

		/**
		 * @brief Lowercased @c original; set only when !isCaseSensitive.
		 */
		std::string lower;

		/**
		 * @brief True if @c original contains an uppercase letter.
		 */
		bool isCaseSensitive = false;

		/**
		 * @brief True if the term must NOT occur in the entry.
		 */
		bool negated = false;
	};

	/**
	 * @brief Borrows the searchable path, basename, or unmount key from the input.
	 */
	std::string_view filterTargetView(std::string_view path, bool namesOnly, bool unmountKey = false);

	/**
	 * @brief Returns the indices of @p files matching @p query, using
	 * SIMD-accelerated substring search.
	 *
	 * @param files Paths to evaluate in their original order.
	 * @param query Filter expression to evaluate.
	 * @param precomputedLower Optional array parallel to @p files holding each
	 *        entry already lowercased. Callers that run the same list through many
	 *        queries in a row (e.g. live filter preview, once per keystroke) can
	 *        pass this to lowercase each entry once instead of per call. When
	 *        nullptr, entries are lowercased on every call.
	 */
	std::vector<std::size_t> filterFilesIndices(const std::vector<std::string>& files, const std::string& query,
		const std::vector<std::string>* precomputedLower = nullptr);

	/**
	 * @brief As filterFilesIndices, but borrows candidate strings for the duration of the call.
	 */
	std::vector<std::size_t> filterViewIndices(const std::vector<std::string_view>& files, const std::string& query,
		const std::vector<std::string>* precomputedLower = nullptr);

	/**
	 * @brief One OR-branch of a query: every positive term in the group must match
	 * (AND semantics). A query is a list of such groups; an entry matches if ANY
	 * group's positive terms are all satisfied (OR semantics). Negated terms
	 * (see @c QueryToken::negated) are parsed into their group but applied
	 * globally, to the whole query.
	 */
	using QueryGroup = std::vector<QueryToken>;

	/**
	 * @brief True if @p query ends in an unpaired backslash (a dangling escape).
	 */
	bool hasDanglingBackslash(const std::string& query);

	/**
	 * @brief Parses a query into OR-ed groups of AND-ed terms (grammar documented in filterQuery.cpp).
	 */
	std::vector<QueryGroup> buildQueryGroups(const std::string& query,
		bool* trailingEmptyGroup = nullptr);

	/**
	 * @brief True if any term in any group is negated ('!').
	 */
	bool groupsHaveNegation(const std::vector<QueryGroup>& groups);

	/**
	 * @brief Like filterFilesIndices, but tests only the previously established
	 * @p candidateIndices (incremental narrowing for the live preview).
	 */
	std::vector<std::size_t> filterFilesIndicesSubset(
		const std::vector<std::string>& files,
		const std::vector<std::size_t>& candidateIndices,
		const std::string& query,
		const std::vector<std::string>* precomputedLower);

	/**
	 * @brief Incremental filtering of borrowed candidate strings; indices retain source order.
	 */
	std::vector<std::size_t> filterViewIndicesSubset(
		const std::vector<std::string_view>& files,
		const std::vector<std::size_t>& candidateIndices,
		const std::string& query,
		const std::vector<std::string>* precomputedLower);
}
