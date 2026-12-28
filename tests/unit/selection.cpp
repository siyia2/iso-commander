// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file selection.cpp
 * @brief Checks selection parsing, ranges, duplicates and invalid indices.
 */

#include "../common/testHarness.h"

import isocmd.frontend.tui.input.parsing.tokenize;
import isocmd.frontend.tui.input.parsing.indices;
import isocmd.frontend.tui.selection.pending;
import isocmd.backend.selection.state;
import isocmd.backend.ops.shared.results;

namespace isocmd_tests {
	/**
	 * @brief Exercise valid and malformed list indices.
	 */
	static void strictIndexParsing() {
		using namespace index_parsing;
		int lo = 0, hi = 0;
		CHECK(parseIndexRange("7-3", lo, hi) == ParseResult::Ok && lo == 3 && hi == 7);
		CHECK(parseIndexRange("1", lo, hi) == ParseResult::Ok && lo == 1 && hi == 1);
		const auto max = std::to_string(std::numeric_limits<int>::max());
		CHECK(parseIndexRange(max, lo, hi) == ParseResult::Ok && hi == std::numeric_limits<int>::max());
		const auto overflow = max + "0";
		CHECK(parseIndexRange(overflow, lo, hi) == ParseResult::OutOfRange);
		CHECK(parseIndexRange("1-" + overflow, lo, hi) == ParseResult::OutOfRange);
		CHECK(parseIndexRange(overflow + "-x", lo, hi) == ParseResult::Malformed);
		CHECK(parseIndexRange("x-" + overflow, lo, hi) == ParseResult::Malformed);
		for (std::string_view token : {"", "0", "01", "-1", "+1", "1-", "1-2-3", "1^", "1-02", "1x"}) {
			CHECK(parseIndexRange(token, lo, hi) == ParseResult::Malformed);
		}
	}

	/**
	 * @brief Verify that staged paths retain their identity as the view changes.
	 */
	static void pendingSelection() {
		using namespace select_shared::pending;
		const std::vector<std::string> source{"a.iso", "b.iso", "c.iso", "d.iso"};
		const std::vector<std::string> view{"d.iso", "b.iso"};
		std::vector<std::string> paths;
		bool hasPending = false, redraw = false;
		CHECK(!stagePending("0 01 1-3 999999999999 2^^ 1-4-2;", paths, hasPending, redraw, view, source));
		CHECK(paths.empty() && !hasPending && !redraw);
		CHECK(!stagePending("/1;", paths, hasPending, redraw, view, source));
		CHECK(!stagePending("1", paths, hasPending, redraw, view, source));
		CHECK(stagePending("2-1 3-2^ 1^; 4^", paths, hasPending, redraw, view, source));
		CHECK(hasPending && redraw);
		CHECK(paths == std::vector<std::string>({"d.iso", "b.iso", "c.iso", "a.iso"}));
		CHECK(stagePending("1 1^;", paths, hasPending, redraw, view, source));
		CHECK(paths.size() == 4);
		const std::vector<std::string> reordered{"c.iso", "a.iso", "a.iso", "d.iso"};
		CHECK(resolveIndices(paths, reordered, false) == std::vector<std::size_t>({1, 2, 4}));
		CHECK(paths.size() == 4);
		CHECK(joinTokens(compressRuns(resolveIndices(paths, reordered, true))) == "1-2 4");
		CHECK(paths == std::vector<std::string>({"d.iso", "c.iso", "a.iso"}));
	}

	/** @brief Reuse display tokens and invalidate on same-size source or selection changes. */
	static void pendingDisplayProjection() {
		SelectionViewState state;
		std::vector<std::string> source{"a.iso", "b.iso", "c.iso"};
		state.isoPending.paths = {"b.iso"};
		refreshPendingDisplay(state, source);
		CHECK(state.pendingIndices == std::vector<std::string>{"2"});
		state.pendingIndices.clear();
		refreshPendingDisplay(state, source);
		CHECK(state.pendingIndices == std::vector<std::string>{"2"});
		std::swap(source[0], source[1]);
		refreshPendingDisplay(state, source, 1);
		CHECK(state.pendingIndices == std::vector<std::string>{"1"});
		state.isoPending.paths = {"c.iso"};
		state.isoPending.invalidateDisplay();
		refreshPendingDisplay(state, source, 1);
		CHECK(state.pendingIndices == std::vector<std::string>{"3"});
		std::vector<std::string> other{"c.iso", "b.iso", "a.iso"};
		refreshPendingDisplay(state, other, 1);
		CHECK(state.pendingIndices == std::vector<std::string>{"1"});
		std::swap(other[0], other[2]);
		state.isoPending.invalidateDisplay();
		refreshPendingDisplay(state, other, 1);
		CHECK(state.pendingIndices == std::vector<std::string>{"3"});
		state.isoPending.paths.clear();
		refreshPendingDisplay(state, source);
		CHECK(state.pendingIndices.empty() && !state.hasPendingSelection);
	}

	/**
	 * @brief Exercise selection parsing.
	 */
	void selection() {
		strictIndexParsing();
		pendingSelection();
		pendingDisplayProjection();

		const std::vector<std::string> files(10, "image.iso");
		std::unordered_set<int> selected;
		verboseResults.clearInputErrors();
		tokenizeInput("1 3-5 8-6 3 10", files, selected);
		CHECK(selected == std::unordered_set<int>({1, 3, 4, 5, 6, 7, 8, 10}));
		CHECK(verboseResults.view().uniqueErrorTokenMessages.empty());
		selected.clear();
		tokenizeInput("0 01 11 999999999999999 1-11 1-2-3 -2 2x 4", files, selected);
		CHECK(selected == std::unordered_set<int>({4}));
		const auto& errors = verboseResults.view().uniqueErrorTokenMessages;
		CHECK(errors.size() == 3);
		for (std::string_view label : {"Invalid inputs", "Invalid indices", "Invalid range"}) {
			CHECK(std::any_of(errors.begin(), errors.end(), [&](const auto& e) { return e.find(label) != std::string::npos; }));
		}
		verboseResults.clearInputErrors();
		selected.clear();
		tokenizeInput("01 01 02-3 10-11", files, selected);
		CHECK(selected.empty());
		for (std::string_view message : {"Invalid index: '01'", "Invalid input: '02-3'", "Invalid range: '10-11'"}) {
			CHECK(std::ranges::any_of(errors, [&](const auto& e) { return e.contains(message); }));
		}
		verboseResults.clearInputErrors();
		tokenizeInput("1", {}, selected);
		CHECK(selected.empty());
		CHECK(verboseResults.view().uniqueErrorTokenMessages.size() == 1);
		verboseResults.clearInputErrors();
	}
} // namespace isocmd_tests
