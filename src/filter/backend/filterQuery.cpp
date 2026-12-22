// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file filterQuery.cpp
 * @brief Query parsing and matching against candidate entries.
 */

module;

// Parses filter expressions and matches entries using case-aware substring search.

#include <emmintrin.h>

module isocmd.filter.backend.filterQuery;

import std;
import isocmd.infra.threadCaps;
import isocmd.threadpool.threadpool;
import isocmd.threadpool.workerGroup;
import isocmd.util.stringManipulation;

/**
 * @brief Borrows the full path, basename, or basename without its final ~hash.
 * @note The returned view must not outlive the source path.
 */
std::string_view filterTargetView(std::string_view path, bool namesOnly, bool unmountKey) {

	if (!namesOnly && !unmountKey) return path;

	const auto slash = path.find_last_of('/');
	if (slash != std::string_view::npos)
		path.remove_prefix(slash + 1);

	if (unmountKey) {
		const auto tilde = path.find_last_of('~');
		if (tilde != std::string_view::npos)
			path = path.substr(0, tilde);
	}

	return path;

}

// ─── SIMD Search Implementation (SSE2) ───────────────────────────────────────

/**
 * @brief Returns true if @p pattern occurs anywhere in @p text, using SSE2
 * to scan 16 start positions per iteration.
 *
 * Broadcasts the pattern's first and last byte into two 128-bit registers,
 * loads two 16-byte blocks of @p text (at @c i and @c i + m - 1), and ANDs
 * their equality masks. Every set bit is a start position whose first and
 * last bytes match; only those candidates are verified by comparing the
 * @c m - 2 middle bytes with @c memcmp. Single-byte patterns use @c memchr.
 * The final (fewer than 16) start positions are handled by a scalar loop
 * that begins exactly where the vector loop stopped, so no position is
 * skipped or tested twice.
 *
 * Complexity: O(n) scan plus one verification per first/last-byte hit; worst
 * case O(n * m) for adversarial input where many positions share both end
 * bytes with the pattern.
 *
 * Platform: requires x86/x86-64 (SSE2 is part of the x86-64 baseline) and a
 * GCC, providing @c __builtin_ctz. Not buildable on other architectures
 * as written.
 *
 * Safety: the vector loop runs only while @c i + m + 15 <= n, so both
 * unaligned 16-byte loads stay inside @p text. Bounds are written as
 * additions (@c i + m <= n) rather than @c n - m, and @c m <= n is checked
 * first, so no unsigned subtraction can wrap.
 *
 * Case handling is the caller's job: pass already-lowercased text/pattern
 * for a case-insensitive match.
 *
 * @param text    The text to search within.
 * @param pattern The substring to look for.
 * @return true if @p pattern occurs in @p text. An empty @p pattern, or one
 *         longer than @p text, never matches.
 */
static bool simdSearchExists(std::string_view text, std::string_view pattern)
{

	const std::size_t n = text.size();
	const std::size_t m = pattern.size();
	if (m == 0 || m > n) return false;

	if (m == 1) return std::memchr(text.data(), pattern[0], n) != nullptr;

	const char* const t = text.data();
	const char* const p = pattern.data();
	const __m128i first = _mm_set1_epi8(p[0]);
	const __m128i last = _mm_set1_epi8(p[m - 1]);
	std::size_t i = 0;

	for (; i + m + 15 <= n; i += 16) {
		const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(t + i));
		const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(t + i + m - 1));
		unsigned mask = static_cast<unsigned>(_mm_movemask_epi8(
			_mm_and_si128(_mm_cmpeq_epi8(a, first), _mm_cmpeq_epi8(b, last))));

		while (mask != 0) {
			const unsigned bit = static_cast<unsigned>(__builtin_ctz(mask));
			// First and last bytes already match; compare the middle (m - 2 bytes).
			if (std::memcmp(t + i + bit + 1, p + 1, m - 2) == 0) return true;
			mask &= mask - 1;
		}
	}

	// Scalar tail for the remaining start positions.
	for (; i + m <= n; ++i) {
		if (t[i] == p[0] && std::memcmp(t + i + 1, p + 1, m - 1) == 0) return true;
	}

	return false;

}

// ─── Query parsing ───────────────────────────────────────────────────────────

/**
 * @brief True if @p query ends in an unpaired backslash, i.e. an escape
 * still waiting for the character it escapes. Backslashes pair left to
 * right ("\\\\" is one literal '\'), so only an odd-length trailing run is
 * dangling.
 */
bool hasDanglingBackslash(const std::string& query) {

	std::size_t run = 0;
	for (std::size_t i = query.size(); i > 0 && query[i - 1] == '\\'; --i)
		++run;
	return (run % 2) == 1;

}

/**
 * @brief Checks if a character is one of the escapable query delimiters or special characters.
 *
 * @param c The character to check.
 * @return True if the character can be escaped by a backslash, false otherwise.
 */
static inline bool isEscapableChar(char c) {

	return c == '&' || c == ';' || c == '!' || c == '\\';

}

/**
 * @brief Finalizes the current search term, constructs its QueryToken with case sensitivity analysis,
 *        and appends it to the active query group if non-empty.
 * @param term The string buffer containing the current term.
 * @param negate Reference to the negation flag for the current term.
 * @param group Reference to the active QueryGroup being built.
 */
static void finishTerm(std::string& term, bool& negate, QueryGroup& group) {

	const bool wasNegated = negate;
	negate = false;    // reset even when the term is empty (a lone "!")
	if (term.empty()) return;

	QueryToken qt;
	qt.original        = std::move(term);
	qt.negated         = wasNegated;
	qt.isCaseSensitive = std::any_of(
		qt.original.begin(), qt.original.end(),
		[](unsigned char c) { return std::isupper(c); });

	if (!qt.isCaseSensitive) {
		qt.lower = qt.original;
		toLowerInPlace(qt.lower);
	}

	group.push_back(std::move(qt));
	term.clear();

}

/**
 * @brief Finalizes the current term and pushes the active query group into the collection if not
 * empty.
 *
 * @param term The string buffer containing the current term.
 * @param negate Reference to the negation flag.
 * @param group Reference to the active QueryGroup.
 * @param groups Reference to the vector of QueryGroups.
 */
static void finishGroup(std::string& term, bool& negate, QueryGroup& group, std::vector<QueryGroup>& groups) {

	finishTerm(term, negate, group);
	if (!group.empty()) {
		groups.push_back(std::move(group));
		group.clear();
	}

}

/**
 * @brief Processes a single character from the query string during parsing.
 *
 * @param query The full query string.
 * @param i Current index in the query string (passed by reference to allow advancing past escaped characters).
 * @param term The string buffer for the current term being accumulated.
 * @param negate Reference to the term negation flag.
 * @param sawOr Reference to the flag indicating if at least one unescaped ';' was encountered.
 * @param group Reference to the active QueryGroup.
 * @param groups Reference to the collection of QueryGroups.
 */
static void processQueryChar(const std::string& query, std::size_t& i,
	std::string& term, bool& negate, bool& sawOr,
	QueryGroup& group, std::vector<QueryGroup>& groups) {

	const char c = query[i];

	// A backslash with nothing after it is a dangling escape (mid-typing,
	// or backspaced onto it). It has no delimiter to escape, so ignore it
	// instead of searching for a literal '\'.
	if (c == '\\' && i + 1 == query.size()) return;

	// Backslash escapes only '&', ';', '!' and '\' itself. A backslash
	// before any other character remains part of the search term.
	if (c == '\\' && i + 1 < query.size() && isEscapableChar(query[i + 1])) {
		term.push_back(query[++i]);
	} else if (c == '&') {
		finishTerm(term, negate, group);
	} else if (c == ';') {
		sawOr = true;
		finishGroup(term, negate, group, groups);
	} else if (c == '!' && term.empty() && !negate) {
		// Unescaped '!' at the start of a term: negate it. Any later '!'
		// in the same term (including a second leading one) is literal.
		negate = true;
	} else {
		term.push_back(c);
	}

}

/**
 * @brief Parses a query string into OR-ed groups of AND-ed terms.
 *
 * Grammar:
 * @code
 *   query := group (';' group)*       // unescaped ';' = OR
 *   group := term  ('&' term)*        // unescaped '&' = AND
 *   term  := '!'? text                // leading unescaped '!' negates the term
 *   escape := '\\&' | '\\;' | '\\!' | '\\\\'   // literal '&', ';', '!' or '\'
 * @endcode
 * AND binds tighter than OR, so "a&b;c" means (a AND b) OR c.
 * Use "\\&" or "\\;" to search for a literal delimiter, "\\!" for a literal
 * '!', and "\\\\" for a literal backslash. A backslash before any other
 * character is preserved as part of the term.
 *
 * Negation: an unescaped '!' at the very START of a term negates that term.
 * Negation is global: a negated term excludes entries containing it
 * regardless of which OR-group it was written in. "a;b&!t&!g" means
 * "(a OR b) AND NOT t AND NOT g", and "!a;b" means "contains b and does not
 * contain a". A '!' elsewhere in a term is literal. Only the first '!' of a
 * term negates: "!!a" negates the literal text "!a". A lone "!" is an empty
 * term and is dropped, like any other empty term.
 *
 * Empty terms and empty groups are dropped: "a&&b" is "a&b", "a;;b" is
 * "a;b", and "a&" is "a".
 *
 * Matching is "smart case" per term: a term containing at least one
 * uppercase letter is matched case-sensitively against the original text,
 * while an all-lowercase term is matched case-insensitively (its @c lower
 * form is searched against the lowercased text). Applies to negated terms
 * the same way.
 *
 * @param query The query string to parse.
 * @param trailingEmptyGroup Optional out-parameter. Set to true when the
 *        query contains an unescaped ';' AND its last OR-branch has no term
 *        yet ("clon;", "clon;&", "clon;!"). The returned groups are
 *        unaffected (the empty branch is still dropped); this only lets the
 *        live preview tell "clon;" apart from "clon". Set to false
 *        otherwise, including for "a;;b" and ";a", where the empty branch is
 *        not last.
 * @return The groups in query order. Empty if the query contains no
 *         non-empty term (e.g. "", ";;", "&" or "!").
 */
std::vector<QueryGroup> buildQueryGroups(const std::string& query,
	bool* trailingEmptyGroup) {

	std::vector<QueryGroup> groups;
	QueryGroup group;
	std::string term;
	bool negate = false;   // the term currently being built started with an unescaped '!'
	bool sawOr  = false;   // at least one unescaped ';' has been seen
	term.reserve(query.size());

	for (std::size_t i = 0; i < query.size(); ++i) {
		processQueryChar(query, i, term, negate, sawOr, group, groups);
	}

	// The last OR-branch is still empty if nothing has accumulated since the
	// final ';' (checked before finishGroup() flushes it). A pending '!' with
	// no text yet counts as a started term, so "clon;!" is not an empty branch.
	if (trailingEmptyGroup)
		*trailingEmptyGroup = sawOr && group.empty() && term.empty() && !negate;

	finishGroup(term, negate, group, groups);
	return groups;

}

/**
 * @brief True if any term in any group is case-insensitive, i.e. a
 * lowercased copy of each entry is needed to evaluate the query.
 */
static bool groupsNeedLower(const std::vector<QueryGroup>& groups) {

	for (const auto& group : groups)
		for (const auto& qt : group)
			if (!qt.isCaseSensitive) return true;
	return false;

}

/**
 * @brief True if any term in any group is negated ('!').
 *
 * Negation breaks the monotonicity that incremental narrowing relies on:
 * extending a negated term ("!a" -> "!ab") WIDENS the match set, because
 * entries containing "a" but not "ab" start to match. The live preview
 * therefore never narrows incrementally from a negated query.
 */
bool groupsHaveNegation(const std::vector<QueryGroup>& groups) {

	for (const auto& group : groups)
		for (const auto& qt : group)
			if (qt.negated) return true;
	return false;

}

/**
 * @brief Tests one entry against a parsed query.
 *
 * Negation is GLOBAL: every negated term, in any group, excludes the whole
 * query. An entry matches when
 *  1. none of the negated terms occurs in it, AND
 *  2. at least one group is satisfied by its positive (non-negated) terms
 *     (OR across groups, AND within a group). Groups that contain only
 *     negated terms are skipped. If the query has no positive term at all,
 *     step 2 is skipped and the entry matches once step 1 passes.
 *
 * So "a;b&!t&!g" means "(a OR b) AND NOT t AND NOT g". Short-circuits at
 * every level; the cheap exclusion pass runs first.
 *
 * @param groups    Parsed query (see @c buildQueryGroups); must be non-empty.
 * @param file      The entry text, original case.
 * @param fileLower The entry text lowercased. May be nullptr only when
 *                  @c groupsNeedLower(groups) is false.
 */
static bool matchesAnyGroup(const std::vector<QueryGroup>& groups,
	std::string_view file,
	const std::string* fileLower)
{

	const auto termHit = [&](const QueryToken& qt) {

		return qt.isCaseSensitive
			? simdSearchExists(file, qt.original)
			: simdSearchExists(*fileLower, qt.lower);

	};

	// Pass 1: global exclusions. Also notes whether any positive term exists.
	bool hasPositive = false;
	for (const auto& group : groups) {
		for (const auto& qt : group) {
			if (qt.negated) {
				if (termHit(qt)) return false;
			} else {
				hasPositive = true;
			}
		}
	}
	if (!hasPositive) return true;   // exclusion-only query

	// Pass 2: OR over groups, AND over each group's positive terms.
	for (const auto& group : groups) {
		bool groupHasPositive = false;
		bool allMatch = true;
		for (const auto& qt : group) {
			if (qt.negated) continue;
			groupHasPositive = true;
			if (!termHit(qt)) {
				allMatch = false;
				break;
			}
		}
		if (groupHasPositive && allMatch) return true;
	}
	return false;

}

// ─── Core filter engine ──────────────────────────────────────────────────────

// A full list uses the identity projection. Subset positions are projected
// to their original file indices before accessing either the path or its cache.
namespace {
	using Indices = std::vector<std::size_t>;
	using LowerCache = std::vector<std::string>;

		/** @brief Share chunk scheduling across owned, borrowed and projected path lists. */
		void collectFilterChunks(std::size_t count, Indices& result,
			const std::function<Indices(std::size_t, std::size_t)>& match) {
			if (!count || !GlobalThreadCaps::FILTER_THREAD_CAP) return;
			auto& pool = getStaticThreadPool();
			const auto workers = std::min({pool.threadCount(), GlobalThreadCaps::FILTER_THREAD_CAP, count});
			const auto step = 1 + (count - 1) / workers;
			std::vector<Indices> chunks(workers);
			WorkerGroup<void> group(pool, workers);
			for (std::size_t begin = 0; begin < count; begin += step) {
				const auto end = std::min(count, begin + step);
				group.submit([&match, &hits = chunks[begin / step], begin, end] {
					hits = match(begin, end);
				});
			}
			auto chunk = chunks.begin();
			group.collect([&] {
				result.insert(result.end(), chunk->begin(), chunk->end());
				++chunk;
			});
		}

	/** @brief Resolve the lowercase key, using worker-local storage when needed. */
	const std::string* filterKey(std::string_view path, std::size_t index,
		const LowerCache* cache, bool lower, bool useScratch, std::string& scratch) {
		if (useScratch) {
			scratch = path;
			toLowerInPlace(scratch);
			return &scratch;
		}
		return lower ? &(*cache)[index] : nullptr;
	}

	/**
		 * @brief Match full or projected indices in parallel and combine hits in candidate order.
		 */
		Indices filterRange(std::span<const std::string> owned, std::span<const std::string_view> borrowed,
			const std::string& query, const LowerCache* cache,
			const Indices* candidates) {

			const auto fileCount = owned.empty() ? borrowed.size() : owned.size();
			const auto count = candidates ? candidates->size() : fileCount;
			const auto index = [candidates](std::size_t pos) {
				return candidates ? (*candidates)[pos] : pos;
			};

			if (!fileCount || !count || query.empty()) return {};

			const auto groups = buildQueryGroups(query);
			Indices result;
			result.reserve(count);
			if (groups.empty()) {
				for (std::size_t i = 0; i < count; ++i)
					result.push_back(index(i));
				return result;
			}

			const bool lower = groupsNeedLower(groups);
			const bool useScratch = lower && (!cache || cache->size() != fileCount);

			auto match = [&](std::size_t first, std::size_t last) {
				Indices hits;
				hits.reserve((last - first) / 4);
				std::string scratch;
				if (useScratch)
					scratch.reserve(256);

				for (auto pos = first; pos < last; ++pos) {
					const auto i = index(pos);
					const std::string_view path = owned.empty() ? borrowed[i] : std::string_view(owned[i]);
					const auto* key = filterKey(path, i, cache, lower, useScratch, scratch);
					if (matchesAnyGroup(groups, path, key))
						hits.push_back(i);
				}
				return hits;
			};

			collectFilterChunks(count, result, match);
			return result;
		}
} // namespace

/**
 * @brief Return matching indices for the complete list of owned paths.
 */
Indices filterFilesIndices(const std::vector<std::string>& files, const std::string& query,
	const LowerCache* cache) {

	return filterRange(files, {}, query, cache, nullptr);

}

/**
 * @brief Return matching indices without copying the borrowed path strings.
 */
Indices filterViewIndices(const std::vector<std::string_view>& files, const std::string& query,
	const LowerCache* cache) {

	return filterRange({}, files, query, cache, nullptr);

}

/**
 * @brief Test only the supplied candidate indices and retain their original ordering.
 */
Indices filterFilesIndicesSubset(const std::vector<std::string>& files, const Indices& candidates,
	const std::string& query, const LowerCache* cache) {

	return filterRange(files, {}, query, cache, &candidates);

}

/**
 * @brief Filter borrowed paths through the candidate indices, preserving repeated matches.
 */
Indices filterViewIndicesSubset(const std::vector<std::string_view>& files, const Indices& candidates,
	const std::string& query, const LowerCache* cache) {

	return filterRange({}, files, query, cache, &candidates);

}
