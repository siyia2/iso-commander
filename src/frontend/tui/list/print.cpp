// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file print.cpp
 * @brief Paginated list rendering, selection markers and refresh banners.
 */

module isocmd.frontend.tui.list.print;

import isocmd.backend.ops.mounts.paths;
import std;
import isocmd.frontend.tui.input.history;
import isocmd.backend.database.isoList;
import isocmd.backend.config.paths;
import isocmd.backend.infra.refreshState;
import isocmd.backend.filter.engine;
import isocmd.backend.config.display;
import isocmd.frontend.tui.list.view;
import isocmd.frontend.util.terminal.syncOutput;
import isocmd.frontend.util.terminal.size;
import isocmd.frontend.util.terminal.textWidth;
import isocmd.frontend.util.display.themes;
import isocmd.backend.text.strings;

namespace fs = std::filesystem;

/**
 * @brief Clear screen + scrollback, home cursor, reset attributes. Emitted inside the
 * sync frame so the clear and the new content are presented atomically.
 */
constexpr std::string_view kClearSeq = "\033[2J\033[3J\033[H\033[0m";

/**
 * @brief Target block size and maximum retained capacity per list-type buffer.
 * Individual rows and pending selections may temporarily exceed this size.
 */
constexpr std::size_t kMaxRetainedCapacity = 256u << 10; /**< 256 KiB */
constexpr std::size_t kBlockSize = kMaxRetainedCapacity / 2;

namespace {
	/**
	 * @brief Which list a frame is being rendered for. Each kind owns its own retained buffer.
	 */
	enum class ListKind : std::size_t { Iso, Image, Mounted, Count };

	/**
	 * @brief Retrieves a thread-local retained string buffer specific to the given list kind.
	 *
	 * Each list kind owns its independent buffer, ensuring rendering one list type
	 * never grows, shrinks, or reallocates the buffer used by another.
	 *
	 * @note Selection is by kind only. printList() maps ISO_FILES -> Iso,
	 *       IMAGE_FILES -> Image, and *every other* listType (notably
	 *       MOUNTED_ISOS) to Mounted. An unexpected listType therefore shares
	 *       the Mounted buffer rather than getting one of its own.
	 *
	 * @param kind The category of the list (@c ListKind).
	 * @return std::string& Reference to the retained thread-local buffer.
	 */
	std::string& bufferFor(ListKind kind) {
		static thread_local std::array<std::string, static_cast<std::size_t>(ListKind::Count)> buffers;
		return buffers[static_cast<std::size_t>(kind)];
	}

	/**
	 * @brief Computes the number of decimal digits required to represent a value.
	 *
	 * @param value Unsigned numeric value.
	 * @return std::size_t The digit count (value 0 evaluates to 1 digit).
	 */
	std::size_t digitCount(std::size_t value) noexcept {
		std::size_t d = 1;
		while (value >= 10) { value /= 10; ++d; }
		return d;
	}

	/**
	 * @brief Formats an integer value with right-alignment padding into the output string.
	 *
	 * @note @p width is a *minimum* only. A value whose digit count exceeds
	 *       @p width is appended in full with no truncation.
	 *
	 * @param out   Reference to the destination string buffer.
	 * @param value The numeric value to append.
	 * @param width The minimum formatting column width.
	 */
	void appendNum(std::string& out, std::size_t value, std::size_t width = 0) {
		char buf[20];
		const auto res = std::to_chars(buf, buf + sizeof(buf), value);
		const std::size_t len = static_cast<std::size_t>(res.ptr - buf);
		if (len < width) {
			out.append(width - len, ' ');
		}
		out.append(buf, len);
	}

	/** @brief Keep the sync banner visible throughout import and watcher activity. */
	bool showSyncBanner(const WorkerCoordination& workers) {
		return workers.isImportRunning.load() || workers.isWatcherRunning.load();
	}

	/**
	 * @brief Prepares the background synchronization indicator text if a database import is active.
	 *
	 * Keep the banner through the short presentation interval after a scan.
	 * Suppress it for non-ISO views, an empty ISO store or no filter matches.
	 * Missing or empty folder history selects the no-history message.
	 *
	 * Paged lists use leading blank lines. Unpaged lists use trailing blank
	 * lines and move up one row to place the optional filtering notice.
	 *
	 * @param isIsoMode          True when rendering the ISO list.
	 * @param noFilterResults    True when the view is empty due to filtering.
	 * @param state              Shared refresh state; isImportRunning is sampled.
	 * @param disablePagination  Selects the cursor-up vs. plain-separator layout.
	 * @return std::string The styled sync banner, or an empty string if not syncing.
	 */
	std::string prepareSyncLine(bool isIsoMode, bool noFilterResults, const std::shared_ptr<RefreshState>& state, bool disablePagination) {
		const bool wantSync = isIsoMode && !noFilterResults && !isoListStore.view().empty();
		const bool maybeSyncing = wantSync && showSyncBanner(state->workers);

		if (!maybeSyncing) {
			return "";
		}

		const bool historyOk = !isHistoryFileEmpty(GlobalState::historyFilePath)
		                       && fs::is_regular_file(GlobalState::historyFilePath);
		std::string syncLine;
		syncLine.reserve(192);
		syncLine.append(UI::Palette::Dim);
		if (historyOk) {
			syncLine.append(disablePagination
					? "[↻ Syncing: NewISO → Restructure]\n\n"
					: "\n\n[↻ Syncing: NewISO → Restructure]");
			if (state->refresh.filteringIndicator.load()) {
				syncLine.append(disablePagination
						? "\033[1A\033[K[ℹ  Filtering locked during sync]\n\n"
						: "\n[ℹ  Filtering locked during sync]");
			}
		} else {
			syncLine.append(disablePagination
					? "[No folder history — nothing to sync]\n\n"
					: "\n\n[No folder history — nothing to sync]");
		}
		syncLine.append(UI::Palette::BoldReset);
		return syncLine;
	}

	/**
	 * @brief One display frame, with geometry and colors shared by every row.
	 * The editor owns the source and selection throughout the synchronous draw.
	 */
	struct ListFrame {
		const StringListView& items;
		std::string_view type;
		const std::string& subtype;
		const PrintListContext& ctx;

		const bool iso = type == "ISO_FILES";
		const bool image = type == "IMAGE_FILES";
		const bool mounted = type == "MOUNTED_ISOS";
		const bool noResults = items.empty() && (!iso || !isoListStore.view().empty());
		const UI::Theme c = getTheme();
		const std::size_t columns = terminalColumns();
		const std::size_t usable = columns > 1 ? columns - 1 : 0;
		const std::size_t limit = ctx.unpaginated ? 0 : GlobalState::ITEMS_PER_PAGE;
		const bool paged = limit && items.size() > limit;
		const std::size_t pages = paged ? 1 + (items.size() - 1) / limit : 1;
		const std::size_t page = std::min(ctx.currentPage, pages - 1);
		const std::size_t start = page * limit;
		const std::size_t end = paged ? std::min(start + limit, items.size()) : items.size();
		const std::size_t digits = digitCount(ctx.displayIndexOffset + end);
		std::string& out = bufferFor(iso ? ListKind::Iso : image ? ListKind::Image : ListKind::Mounted);
		std::span<const std::size_t> original{};
		std::size_t originalDigits = 0;

		/**
		 * @brief Size the retained buffer and measure the largest source index on this page.
		 */
		void prepare() {
			if (ctx.showSourceIndices && activeFilter) {
				original = activeFilter->originalIndices;
			}
			// Include the active color sequences so large frames need only one allocation.
			const auto reset = UI::Palette::BoldReset.size();
			auto overhead = std::max(c.index.size(), c.alternateIndex.size()) + digits + 3
				+ 2 * reset + UI::Palette::Reset.size() + (image ? c.image : c.file).size();
			if (mounted && displayConfig::toggleFullListUmount) {
				overhead += c.mount.size() + UI::Palette::Reset.size() + reset + UI::Palette::DimGray.size();
			} else if ((iso || image) && !displayConfig::toggleNamesOnly) {
				overhead += c.label.size() + reset + 1;
			}
			std::size_t capacity = 1024 + (end - start) * overhead;
			for (auto i = start; i < end; ++i) {
				capacity += items[i].size();
			}
			for (auto i = start; i < std::min(end, original.size()); ++i) {
				originalDigits = std::max(originalDigits, digitCount(original[i] + 1));
			}

			if (originalDigits) {
				capacity += (std::min(end, original.size()) - start) * (reset + UI::Palette::DimGray.size() + originalDigits + 1);
			}
			out.clear();
			out.reserve(std::min(capacity, kMaxRetainedCapacity));
			if (ctx.clearFirst) {
				out += kClearSeq;
			}
			out += '\n';
			if (noResults) {
				appendText(out, {c.warning, "No filter results", UI::Palette::Reset, UI::Palette::BoldReset, "\n"});
			}
		}

		/**
		 * @brief Return the byte position for the optional synchronization banner.
		 */
		std::size_t header() {
			if (!paged) {
				return out.size();
			}
			appendText(out, {c.heading, "Page ", c.page});
			appendNum(out, page + 1);
			appendText(out, {c.heading, "/", c.warning});
			appendNum(out, pages);
			appendText(out, {c.heading, " (Items (", c.page});
			appendNum(out, start + 1);
			out += '-';
			appendNum(out, end);
			appendText(out, {c.heading, ")/", c.warning});
			appendNum(out, items.size());
			out.append(c.heading).append(")");
			const auto position = out.size();
			out.append(UI::Palette::BoldReset).append("\n\n");
			return position;
		}

		/**
		 * @brief Align visible indices and optional source badges independently.
		 */
		void prefix(std::size_t i) {
			const auto index = ctx.displayIndexOffset + i;
			out += index % 2 ? c.alternateIndex : c.index;
			appendNum(out, index + 1, digits);
			if (i < original.size()) {
				const auto number = original[i] + 1;
				appendText(out, {":", UI::Palette::BoldReset, UI::Palette::DimGray});
				appendNum(out, number);
				out += '^';
				out.append(originalDigits - digitCount(number) + 1, ' ');
			} else {
				out += ". ";
			}
			out += UI::Palette::BoldReset;
		}

		/**
		 * @brief Return whether the index and filename fit after budgeting the directory.
		 */
		bool file(std::string_view path, std::size_t rowStart, bool badge) {
			const auto [dir, name] = extractDirectoryAndFilename(path, subtype);
			bool fits = false;
			if (!displayConfig::toggleNamesOnly) {
				// With no width limit, or enough room even counting bytes, no clipping is needed.
				if (!usable || (!badge && digits + 3 + dir.size() + name.size() <= usable)) {
					out.append(c.label).append(dir).append(UI::Palette::BoldReset).append("/");
					out.append(iso ? c.file : c.image).append(name);
					return true;
				}
				const auto reserved = visibleWidth(out, rowStart) + utf8Cols(name);
				fits = reserved <= usable;
				if (auto shown = fitListDirectory(dir, reserved, usable)) {
					out += c.label;
					if (shown->size() < dir.size()) {
						out += "…";
					}
					appendText(out, {*shown, UI::Palette::BoldReset, "/"});
				}
			}
			out.append(iso ? c.file : c.image).append(name);
			return fits;
		}

		/**
		 * @brief Preserve the mount directory and hash only in full display mode.
		 */
		void mountPoint(std::string_view path) {
			const auto [dir, name, hash] = parseMountPointComponents(path);
			if (displayConfig::toggleFullListUmount) {
				appendText(out, {c.mount, dir, UI::Palette::Reset, UI::Palette::BoldReset,
				                 c.file, name, UI::Palette::DimGray, hash});
			} else {
				out.append(c.file).append(name);
			}
		}

		/**
		 * @brief Clip the complete row, including its index, to the usable width.
		 */
		void row(std::size_t i) {
			const auto position = out.size();
			prefix(i);
			std::string escaped;
			std::string_view path = items[i];
			if (std::ranges::any_of(path, isTerminalControl)) {
				escaped = terminalText(path);
				path = escaped;
			}
			bool fits = false;
			if (iso || image) {
				fits = file(path, position, i < original.size());
			} else if (mounted) {
				mountPoint(path);
			}
			if (usable && !fits) {
				fitRowToWidth(out, position, usable);
			}
			appendText(out, {UI::Palette::Reset, UI::Palette::BoldReset, "\n"});
		}

		/**
		 * @brief Mark staged source indices with a caret while filtering.
		 */
		void pending() {
			if (!ctx.showPendingIndices || !ctx.hasPendingSelection || ctx.pendingIndices.empty()) {
				return;
			}
			appendText(out, {"\n", c.bracketBg, "Pending Indices [", c.action, "P", UI::Palette::BoldReset,
			                 c.bracketBg, "]: ", image ? c.image : c.file});
			for (std::size_t i = 0; i < ctx.pendingIndices.size(); ++i) {
				if (i) {
					out += ' ';
				}
				const auto& index = ctx.pendingIndices[i];
				if (!activeFilter) {
					out += index;
				} else if (index.contains('-')) {
					appendText(out, {"(", index, ")^"});
				} else {
					out.append(index).push_back('^');
				}
			}
			appendText(out, {UI::Palette::Reset, UI::Palette::BoldReset, "\n"});
		}

		/**
		 * @brief Offer only available page directions.
		 */
		void footer() {
			if (!paged) {
				return;
			}
			out.append("\n").append(c.heading);
			if (page) {
				out += "[PgUp] Prev | ";
			}
			if (page + 1 < pages) {
				out += "[PgDn] Next | ";
			}
			appendText(out, {"[g#] ↵ GoTo", UI::Palette::BoldReset, "\n"});
		}

		/**
		 * @brief Sample the synchronization banner immediately before writing the header.
		 * Completion may race with output; the watcher schedules a fresh frame.
		 */
		void writeHeader(const std::string& banner, std::size_t position) {
			if (!banner.empty() && showSyncBanner(ctx.state->workers)) {
				std::cout.write(out.data(), position);
				std::cout.write(banner.data(), banner.size());
				std::cout.write(out.data() + position, out.size() - position);
			} else {
				std::cout.write(out.data(), out.size());
			}
			out.clear();
		}

		void writeBlock() {
			std::cout.write(out.data(), out.size());
			out.clear();
		}
	};
} // namespace

/**
 * @brief Render small pages before locking; stream large pages in synchronized blocks.
 */
void printList(const StringListView& items, const std::string& listType,
	const std::string& listSubType, const PrintListContext& ctx) {
	ListFrame frame{items, listType, listSubType, ctx};
	const auto banner = prepareSyncLine(frame.iso, frame.noResults, ctx.state, !frame.paged);
	frame.prepare();
	const auto position = frame.header();
	// Small pages retain the existing prepare-before-lock behavior. Large
	// pages emit bounded blocks under one synchronized output guard.
	auto i = frame.start;
	for (; i < frame.end && frame.out.size() < kBlockSize; ++i) {
		frame.row(i);
	}
	if (i == frame.end) {
		frame.footer();
		frame.pending();
		std::lock_guard lock(ctx.state->workers.printMutex);
		SyncOutput sync;
		frame.writeHeader(banner, position);
		std::cout.flush();
	} else {
		std::lock_guard lock(ctx.state->workers.printMutex);
		SyncOutput sync;
		frame.writeHeader(banner, position);
		for (; i < frame.end; ++i) {
			frame.row(i);
			if (frame.out.size() >= kBlockSize) {
				frame.writeBlock();
			}
		}
		frame.footer();
		frame.pending();
		frame.writeBlock();
		std::cout.flush();
	}
	if (frame.out.capacity() > kMaxRetainedCapacity) {
		std::string().swap(frame.out);
	}
}
