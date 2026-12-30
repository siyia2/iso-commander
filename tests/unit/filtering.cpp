// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file filtering.cpp
 * @brief Checks filter grammar and compares randomized results with a scalar reference.
 */

#include "../common/testHarness.h"

import isocmd.backend.filter.engine;
import isocmd.backend.filter.query;
import isocmd.backend.text.strings;

namespace isocmd_tests {
	/**
	 * @brief Checks caller-selected projections without reading display globals.
	 */
	static void filterProjectionCommit() {
		const std::vector<std::string> source{
			"/iso/Alpha/Game.iso", "/iso/Beta/Other.iso", "/iso/Gamma/Game~old~hash"};
		std::vector<std::string> displayed = source;
		bool filtered = false, clear = false;
		std::size_t page = 2;
		FilterCommitContext ctx{displayed, filtered, clear, page, &source};
		activeFilter.reset();
		CHECK(!applyFilterCore("Alpha", ctx, true, false));
		CHECK(displayed == source && !filtered && !clear && page == 2);
		CHECK(applyFilterCore("Alpha", ctx, false, false));
		CHECK(displayed == std::vector<std::string>{source[0]});
		CHECK(activeFilter->originalIndices == Indices{0});
		CHECK(!activeFilter->namesOnly);
		CHECK(applyFilterCore("Other", ctx, true, false));
		CHECK(displayed == std::vector<std::string>{source[1]});
		CHECK(activeFilter->originalIndices == Indices{1});
		CHECK(activeFilter->namesOnly);
		CHECK(!applyFilterCore("hash", ctx, false, true));
		CHECK(displayed == std::vector<std::string>{source[1]});
		CHECK(applyFilterCore("Game~old", ctx, false, true));
		CHECK(displayed == std::vector<std::string>{source[2]});
		CHECK(activeFilter->originalIndices == Indices{2});
		CHECK(!activeFilter->namesOnly);
		activeFilter.reset();
	}

	/** @brief Recheck the full submitted query and ignore keys for other sources or modes. */
	static void preparedFilterCommit() {
		const std::vector<std::string> source{"/Beta/Alpha.iso", "/data/Beta.iso", "/data/Gamma.iso"};
		const std::vector<std::string_view> labels{"Alpha.iso", "Beta.iso", "Gamma.iso"};
		const std::vector<std::string_view> lower{"alpha.iso", "beta.iso", "gamma.iso"};
		const FilterProjection projection{source, labels, lower, true, false};
		std::vector<std::string> displayed{source[0]};
		bool filtered = true, clear = false;
		std::size_t page = 1;
		FilterCommitContext ctx{displayed, filtered, clear, page, &source};
		CHECK(applyFilterCore("beta;", ctx, true, false, &projection));
		CHECK(displayed == std::vector<std::string>{source[1]});
		CHECK(applyFilterCore("beta", ctx, false, false, &projection));
		CHECK(displayed == std::vector<std::string>({source[0], source[1]}));
		const std::vector<std::string> other{source[1], source[2], source[0]};
		ctx.sourceOverride = &other;
		CHECK(applyFilterCore("beta", ctx, true, false, &projection));
		CHECK(activeFilter && activeFilter->originalIndices == Indices{0});
		activeFilter.reset();
	}

	/**
	 * @brief Check that refreshing a filtered view keeps pending paths associated with the right
	 * entries.
	 */
	static void filterRefreshPreservesSelection() {
		std::optional<FilteringState> committed = FilteringState{{1}, "beta", true};
		std::vector<std::string> displayed{"/iso/beta.iso"};
		const std::vector<std::string> oldPaths{"/iso/alpha.iso", "/iso/beta.iso"};
		const std::vector<std::string> refreshed{"/iso/alpha.iso", "/iso/beta-new.iso", "/iso/beta.iso", "/beta/other.iso"};
		bool filtered = true;
		refreshFilterKeepingResults(refreshed, oldPaths, committed, displayed, filtered);
		CHECK(filtered && committed.has_value());
		CHECK(displayed == std::vector<std::string>({"/iso/beta-new.iso", "/iso/beta.iso"}));
		CHECK(committed->originalIndices == Indices({1, 2}));
		const std::vector<std::string> reordered{"/iso/beta.iso", "/iso/beta-new.iso", "/iso/alpha.iso"};
		refreshFilteredSourceIndices(reordered, committed, displayed);
		CHECK(committed->originalIndices == Indices({0, 1}));
		CHECK(displayed == std::vector<std::string>({"/iso/beta.iso", "/iso/beta-new.iso"}));
		refreshFilteredSourceIndices({"/iso/beta.iso"}, committed, displayed);
		CHECK(committed->originalIndices == Indices({0, 1}));
		CHECK(displayed == std::vector<std::string>({"/iso/beta.iso", "/iso/beta-new.iso"}));
		refreshFilterKeepingResults({"/iso/alpha.iso"}, oldPaths, committed, displayed, filtered);
		CHECK(!filtered && !committed.has_value() && displayed.empty());
	}

	/**
	 * @brief Keeps short and heap-backed path matches and their first source indices.
	 */
	static void filterRefreshBorrowedPathIndex() {
		const std::string shortPath = "/a.iso";
		const std::string longPath = "/iso/" + std::string(200, 'x') + ".iso";
		const std::vector<std::string> refreshed{longPath, shortPath, longPath};
		const std::vector<std::string> oldPaths{shortPath, longPath, shortPath};
		std::optional<FilteringState> committed = FilteringState{{0, 1}, "iso", true};
		std::vector<std::string> displayed{shortPath, longPath};
		bool filtered = true;
		refreshFilterKeepingResults(refreshed, oldPaths, committed, displayed, filtered);
		CHECK(filtered && committed.has_value());
		CHECK(displayed == std::vector<std::string>({longPath, shortPath}));
		CHECK(committed->originalIndices == Indices({0, 1}));
		CHECK(refreshed == std::vector<std::string>({longPath, shortPath, longPath}));
		CHECK(oldPaths == std::vector<std::string>({shortPath, longPath, shortPath}));
	}

	/**
	 * @brief Checks deterministic filter grammar and matching cases.
	 */
	void filterGrammar() {
		const std::vector<std::string> files{
			"Ubuntu-22.iso", "ubuntu-24.iso", "Fedora boot.iso", "Fedora.iso",
			"a&b.iso", "a;b.iso", "!bang.iso", "path\\name.iso", "Ubuntu boot.iso"};
		std::vector<std::string_view> views(files.begin(), files.end());
		std::string storage;
		for (const auto& file : files) {
			storage += file;
		}
		toLowerInPlace(storage);
		std::vector<std::string_view> lower;
		std::string_view remaining = storage;
		for (const auto& file : files) {
			lower.push_back(remaining.substr(0, file.size()));
			remaining.remove_prefix(file.size());
		}
		const auto match = [&](const std::string& q, Indices expected) {
			CHECK(filterFilesIndices(files, q) == expected);
			CHECK(filterViewIndices(views, q) == expected);
			CHECK(filterFilesIndices(files, q, &lower) == expected);
			CHECK(filterViewIndices(views, q, &lower) == expected);
			const std::vector<std::string_view> wrongSize{"not the cache"};
			CHECK(filterFilesIndices(files, q, &wrongSize) == expected);
			CHECK(filterViewIndices(views, q, &wrongSize) == expected);
		};
		match("ubuntu", {0, 1, 8});
		match("Ubuntu", {0, 8});
		match("ubuntu&24;fedora", {1, 2, 3});
		match("ubuntu;fedora&!boot", {0, 1, 3});
		match("!boot", {0, 1, 3, 4, 5, 6, 7});
		match("a\\&b", {4});
		match("a\\;b", {5});
		match("\\!bang", {6});
		match("path\\\\name", {7});
		match("ubuntu&&24;", {1});
		match(";!&", {0, 1, 2, 3, 4, 5, 6, 7, 8});
		match("", {});
		match("nonexistent", {});
		match("isoubuntu", {});
		CHECK(filterFilesIndices({}, "ubuntu").empty());
		CHECK(filterFilesIndicesSubset(files, {8, 1, 3, 0}, "ubuntu", nullptr) == Indices({8, 1, 0}));
		CHECK(filterViewIndicesSubset(views, {8, 1, 3, 0}, "ubuntu", nullptr) == Indices({8, 1, 0}));
		CHECK(filterViewIndicesSubset(views, {8, 1, 3, 0}, "ubuntu", &lower) == Indices({8, 1, 0}));

		const Indices repeated{8, 8, 3, 0, 1, 0};
		CHECK(filterFilesIndicesSubset(files, repeated, ";!&", &lower) == repeated);
		CHECK(filterViewIndicesSubset(views, repeated, "ubuntu", &lower) == Indices({8, 8, 0, 1, 0}));
		CHECK(filterFilesIndicesSubset(files, {}, "ubuntu", nullptr).empty());

		// Every possible byte must retain the active locale's original mapping.
		std::string bytes;
		for (int i = 0; i < 256; ++i) {
			bytes.push_back(static_cast<char>(i));
		}
		auto expectedLower = bytes;
		for (auto& c : expectedLower) {
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}
		toLowerInPlace(bytes);
		CHECK(bytes == expectedLower);

		// Borrowed projections must preserve the exact previous label rules.
		CHECK(filterTargetView("/a~b/Game~old~hash", false, true) == "Game~old");
		CHECK(filterTargetView("/a~b/Game~old~hash", true) == "Game~old~hash");
		CHECK(filterTargetView("/a~b/Game~old~hash", false) == "/a~b/Game~old~hash");
		CHECK(filterTargetView("plain.iso", true) == "plain.iso");
		CHECK(filterTargetView("/a/", true).empty());
		CHECK(filterTargetView("~hash", false, true).empty());

		// No-match and all-match commits must leave an existing view untouched.
		const std::vector<std::string> source{"/iso/Alpha.iso", "/iso/beta.iso", "/iso/gamma.iso"};
		std::vector<std::string> displayed{source[1]};
		bool filtered = true, clear = false;
		std::size_t page = 2;
		FilterCommitContext ctx{displayed, filtered, clear, page, &source};
		activeFilter = FilteringState{{1}, "beta", false};
		CHECK(!applyFilterCore("unmatched", ctx, false, false));
		CHECK(applyFilterCore("iso", ctx, false, false));
		CHECK(displayed == std::vector<std::string>{source[1]});
		CHECK(filtered && !clear && page == 2 && activeFilter.has_value());
		CHECK(activeFilter->originalIndices == Indices{1});
		CHECK(activeFilter->query == "beta");
		CHECK(applyFilterCore("gamma", ctx, false, false));
		CHECK(displayed == std::vector<std::string>{source[2]});
		CHECK(filtered && clear && page == 0);
		CHECK(activeFilter->originalIndices == Indices{2});
		activeFilter.reset();

		bool trailing = false;
		buildQueryGroups("ubuntu;", &trailing);
		CHECK(trailing);
		// A pending negation counts as a started branch in the existing parser.
		buildQueryGroups("ubuntu;!", &trailing);
		CHECK(!trailing);
		buildQueryGroups("ubuntu;;fedora", &trailing);
		CHECK(!trailing);

		filterProjectionCommit();
		preparedFilterCommit();
		filterRefreshPreservesSelection();
		filterRefreshBorrowedPathIndex();
	}

	/**
	 * @brief Compares randomized filter results with a scalar reference implementation.
	 */
	void filterRandom() {
		// Independent scalar oracle for simple terms, including SIMD boundary lengths.
		std::mt19937 rng(0x49534f);
		std::vector<std::string> files;
		for (int i = 0; i < 2048; ++i) {
			std::string s;
			for (unsigned n = rng() % 100; n; --n) {
				s += "aBcDeF"[rng() % 6];
			}
			files.push_back(std::move(s));
		}
		for (int i = 0; i < 180; ++i) {
			std::string q;
			for (unsigned n = 1 + rng() % 36; n; --n) {
				q += "abcdef"[rng() % 6];
			}
			if (i % 2 == 0) {
				const auto& s = files[rng() % files.size()];
				if (!s.empty()) {
					q = s.substr(rng() % s.size(), 1 + rng() % 35);
				}
			}
			bool smart = std::any_of(q.begin(), q.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
			Indices expected;
			for (std::size_t j = 0; j < files.size(); ++j) {
				auto text = files[j];
				if (!smart) {
					for (auto& c : text) {
						if (c >= 'A' && c <= 'Z') {
							c += 'a' - 'A';
						}
					}
				}
				if (text.find(q) != std::string::npos) {
					expected.push_back(j);
				}
			}
			CHECK(filterFilesIndices(files, q) == expected);
		}
	}
} // namespace isocmd_tests
