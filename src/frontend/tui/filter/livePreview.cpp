// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file livePreview.cpp
 * @brief Live preview of matching entries as a filter is edited.
 */

/**
 * Updates the displayed filter results as the user types, without committing the filter.
 */

module isocmd.frontend.tui.filter.livePreview;

import std;
import isocmd.backend.platform.posix;
import isocmd.frontend.util.editor.lineEditor;
import isocmd.backend.config.display;
import isocmd.backend.filter.query;
import isocmd.backend.filter.engine;
import isocmd.frontend.util.terminal.syncOutput;
import isocmd.frontend.tui.list.print;
import isocmd.frontend.util.prompts.resize;
import isocmd.frontend.tui.list.view;
import isocmd.frontend.util.display.themes;
import isocmd.backend.text.strings;

/**
 * Constants
 */

namespace {
	using Paths = std::vector<std::string>;
	using Indices = std::vector<std::size_t>;

	/**
	 * @brief Get current geometry for live filtering, with independent fallbacks.
	 */
	posix::winsize previewSize() {
		posix::winsize size{};
		if (posix::ioctl(posix::kSTDOUT_FILENO, posix::kTIOCGWINSZ, &size) != 0) {
			size = {};
		}
		if (!size.ws_row) {
			size.ws_row = 24;
		}
		if (!size.ws_col) {
			size.ws_col = 80;
		}
		return size;
	}

	/**
	 * @brief Account for prompt, header, navigation and wrapped text.
	 */
	std::size_t availableRows(std::size_t rows, bool status, std::size_t extra = 0) {
		const auto reserved = (status ? 6 : 5) + extra;
		return rows > reserved ? rows - reserved : 1;
	}

	/**
	 * @brief Keep the legacy status-line estimate without formatting a temporary string.
	 */
	std::size_t statusOverflow(std::size_t count, const posix::winsize& size) {
		const auto shown = std::min(count, availableRows(size.ws_row, true));
		constexpr std::string_view format = "[preview 1-/ · shown ]";
		constexpr std::string_view hint = " · PgUp/PgDn to scroll";
		const auto digits = std::to_string(count).size();
		const auto bytes = format.size() + std::min<std::size_t>(4, digits) + digits +
			std::to_string(shown).size() + (shown < count ? hint.size() : 0);
		return (bytes - 1) / size.ws_col;
	}

	/**
	 * @brief One editor-owned preview session. An absent projection means the
	 * whole source, while an empty projection represents zero matches.
	 */
	struct LivePreview {
		FilterPreviewContext context;
		const Paths* source = nullptr;
		std::vector<std::string_view> labels;
		std::string lowerText;
		std::vector<std::string_view> lower;
		std::string previous;
		std::optional<Indices> matches;
		std::size_t rows = 12;
		std::size_t cursor = 0;
		std::size_t offset = 0;
		bool primed = false;
		bool painted = false;
		bool active = false;

		/**
		 * @brief Ignore callbacks outside a fully configured filter prompt.
		 */
		bool enabled() const {
			return active && source && !context.listType.empty() && context.pendingIndices &&
				context.hasPendingSelection && context.state;
		}

		/**
		 * @brief Cache derived names only for filename and unmount searches.
		 */
		void prepare(const Paths& files, bool namesOnly, bool unmountKey) {
			source = &files;
			labels.clear();
			lower.clear();
			const bool derived = namesOnly || unmountKey;
			if (derived) {
				labels.reserve(files.size());
			}
			lower.reserve(files.size());
			std::size_t bytes = 0;
			for (const auto& file : files) {
				const auto label = filterTargetView(file, namesOnly, unmountKey);
				if (derived) {
					labels.push_back(label);
				}
				lower.push_back(label);
				bytes += label.size();
			}

			lowerText.clear();
			lowerText.reserve(bytes);
			for (auto label : lower) {
				lowerText.append(label);
			}
			toLowerInPlace(lowerText);

			// Bind views only after the backing string has reached its final size.
			std::string_view remaining = lowerText;
			for (auto& label : lower) {
				label = remaining.substr(0, label.size());
				remaining.remove_prefix(label.size());
			}
		}

		/**
		 * @brief Detect forward typing as opposed to deletion or editing in place.
		 */
		bool extends(const std::string& query) const {
			return query.size() > previous.size() && query.starts_with(previous);
		}

		/**
		 * @brief Narrow only a positive single-group extension of the last query.
		 */
		void filter(const std::string& query) {
			bool trailing = false;
			const auto groups = buildQueryGroups(query, &trailing);
			const bool negative = groupsHaveNegation(groups);
			if (query.empty() || groups.empty() || (trailing && !negative)) {
				matches.reset();
				return;
			}

			const bool narrow = matches && !negative && extends(query) &&
				!hasDanglingBackslash(previous) && !query.contains(';');
			if (labels.empty()) {
				matches = narrow ? filterFilesIndicesSubset(*source, *matches, query, &lower)
				                 : filterFilesIndices(*source, query, &lower);
			} else {
				matches = narrow ? filterViewIndicesSubset(labels, *matches, query, &lower)
				                 : filterViewIndices(labels, query, &lower);
			}
		}

		/**
		 * @brief Clamp the offset so the cursor stays within the visible slice.
		 */
		std::size_t fit(std::size_t count) {
			const auto visible = std::min(rows, count);
			if (!visible) {
				offset = 0;
				return 0;
			}
			const auto first = cursor + 1 > visible ? cursor + 1 - visible : 0;
			offset = std::clamp(offset, first, std::min(cursor, count - visible));
			return visible;
		}

		/**
		 * @brief Estimate physical rows for a label and its ten-byte index prefix.
		 * Lowercasing preserves the label's byte length.
		 */
		std::size_t itemRows(std::size_t index, std::size_t width) const {
			const auto sourceIndex = matches ? (*matches)[index] : index;
			return 1 + (lower[sourceIndex].size() + 9) / width;
		}

		/**
		 * @brief Sample wrapping, then adjust the window for the actual visible rows.
		 */
		std::size_t layout(std::size_t count, const posix::winsize& size) {
			cursor = count ? std::min(cursor, count - 1) : 0;
			rows = GlobalState::ITEMS_PER_PAGE;
			if (rows) {
				return fit(count);
			}

			const bool status = count && count != source->size();
			std::size_t tallest = 1;
			for (std::size_t i = 0; i < std::min<std::size_t>(count, 64); ++i) {
				tallest = std::max(tallest, itemRows(i, size.ws_col));
			}

			const auto extra = status ? statusOverflow(count, size) : 0;
			rows = availableRows(size.ws_row, status, extra + 2 * (tallest - 1));
			const auto visible = fit(count);
			std::size_t physical = 0;
			for (auto i = offset; i < offset + visible; ++i) {
				physical += itemRows(i, size.ws_col);
			}
			if (physical <= rows) {
				return visible;
			}

			rows = std::max<std::size_t>(1, rows / (physical / visible));
			return fit(count);
		}

		/**
		 * @brief Print only the directions in which the user can scroll.
		 */
		void hints(bool down) const {
			if (!offset && !down) {
				return;
			}
			const auto text = !offset ? "[PgDn] ↓" : down ? "[PgUp] ↑ | [PgDn] ↓" : "[PgUp] ↑";
			std::cout << "\r\033[K" << getListColors().head << "\n" << text << "\n";
		}

		/**
		 * @brief Render a borrowed slice without allocating a second index vector.
		 */
		void paint(const std::string& query) {
			const auto size = previewSize();
			// Page changes and resize events only need a new window for the same query.
			if (query != previous) {
				filter(query);
				cursor = offset = 0;
				previous = query;
			}
			const StringListView view = matches ? StringListView(*source, *matches) : StringListView(*source);
			const auto visible = layout(view.size(), size);
			std::size_t page = 0;
			PrintListContext options{*context.pendingIndices, *context.hasPendingSelection, page, context.state};
			options.showPendingIndices = options.showSourceIndices = false;
			options.displayIndexOffset = offset;
			options.unpaginated = true;
			printList(view.window(offset, visible), context.listType, context.listSubType, options);
			hints(offset + visible < view.size());
			painted = true;
		}

		/**
		 * @brief Suppress unchanged queries and incomplete forward escapes.
		 */
		void redisplay(bool forced = false) {
			if (!enabled()) {
				return redisplayPrompt();
			}
			const std::string query(editorLineBuffer ? editorLineBuffer : "");
			const bool repeat = std::exchange(primed, true) && query == previous;
			if (!forced && (repeat || (extends(query) && hasDanglingBackslash(query)))) {
				return redisplayPrompt();
			}

			SyncOutput sync;
			paint(query);
			std::cout << "\n" << std::flush;
			redisplayPrompt();
		}

		/**
		 * @brief Move cursor and window by a page, saturating at either end.
		 */
		int move(bool forward) {
			if (!enabled()) {
				return 0;
			}
			const auto count = matches ? matches->size() : source->size();
			if (!count) {
				cursor = offset = 0;
			}
			if (count <= rows) {
				return 0;
			}
			const auto step = [&](std::size_t value, std::size_t limit) {
				value = std::min(value, limit);
				return forward ? value + std::min(rows, limit - value) : value - std::min(value, rows);
			};
			cursor = step(cursor, count - 1);
			offset = step(offset, count - rows);
			redisplay(true);
			return 0;
		}
	};

	LivePreview preview;
} // namespace

/**
 * @brief Check whether a preview frame has replaced the original list.
 */
bool livePreviewWasRepainted() {
	return preview.painted;
}

/**
 * @brief Borrow the source until the editor guard releases the session.
 */
FilterProjection configureLivePreview(const FilterPreviewContext& context, const std::vector<std::string>& files,
	bool namesOnly, bool unmountKey) {
	preview.context = context;
	preview.prepare(files, namesOnly, unmountKey);
	return {files, preview.labels, preview.lower, namesOnly, unmountKey};
}

/**
 * @brief Update the list on resize even if the query has not changed.
 */
bool repaintLivePreviewOnResizeIfConfigured() {
	if (!preview.enabled()) {
		return false;
	}
	preview.paint(editorLineBuffer ? editorLineBuffer : "");
	return true;
}

/**
 * @brief Reuse the precomputed labels while starting a fresh prompt.
 */
void resetLivePreviewIteration() {
	preview.previous.clear();
	preview.matches.reset();
	preview.cursor = preview.offset = 0;
	preview.rows = GlobalState::ITEMS_PER_PAGE;
	if (!preview.rows) {
		preview.rows = availableRows(previewSize().ws_row, true);
	}
	preview.primed = false;
	preview.active = true;
}

/**
 * @brief Stop accepting editor callbacks while the filter is committed.
 */
void deactivateLivePreview() {
	preview.active = false;
}

/**
 * @brief Route redisplay and page keys to the live preview.
 */
LivePreviewLineEditorGuard::LivePreviewLineEditorGuard() {
	editorRedisplayHook = [] { preview.redisplay(); };
	editorBindKeySequence("\x1b[5~", [](int, int) { return preview.move(false); });
	editorBindKeySequence("\x1b[6~", [](int, int) { return preview.move(true); });
}

/**
 * @brief Restore history navigation and release borrowed preview state.
 */
LivePreviewLineEditorGuard::~LivePreviewLineEditorGuard() {
	editorBindKeySequence("\x1b[5~", editorPreviousHistory);
	editorBindKeySequence("\x1b[6~", editorNextHistory);
	preview = {};
	editorRedisplayHook = editorRedisplay;
}
