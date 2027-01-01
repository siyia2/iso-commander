// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file rendering.cpp
 * @brief Checks themes, text width, list rendering and pagination.
 */

#include "../common/testHarness.h"

import isocmd.backend.ops.mounts.paths;
import isocmd.frontend.util.display.themes;
import isocmd.backend.text.strings;
import isocmd.frontend.util.terminal.resizeChannel;
import isocmd.frontend.util.output.verbose;
import isocmd.backend.config.settings;
import isocmd.frontend.util.terminal.textWidth;
import isocmd.frontend.util.prompts.pause;
import isocmd.frontend.util.write2usb.truncate;
import isocmd.backend.units.size;
import isocmd.backend.infra.refreshState;
import isocmd.backend.filter.engine;
import isocmd.frontend.tui.list.print;
import isocmd.frontend.tui.list.loader;
import isocmd.frontend.tui.list.view;
import isocmd.frontend.tui.nav.pagination;
import isocmd.backend.database.isoList;
import isocmd.backend.search.images.cache;
import isocmd.backend.config.display;
import isocmd.backend.infra.scopeGuards;
import isocmd.backend.converters.shared.imageFormat;

namespace isocmd_tests {
	/**
	 * @brief Checks fixed IDX inline labels, themed colon colors and original body colors.
	 */
	static void checkOperationColors() {
		CHECK_EQ(terminalText("β\x1b[2J\n\x7f"), "β\\x1B[2J\\x0A\\x7F");
		using namespace UI::Palette;
		const auto c = getTheme();
		const auto& palette = *getActiveTheme();
		CHECK(c.label == (globalTheme == "original" ? BoldReset : palette.muted));
		CHECK(c.success == (globalTheme == "original" ? Green : palette.primary));
		CHECK(c.action == (globalTheme == "original" ? Green : palette.accent));
		constexpr std::pair<std::string_view, std::string_view> expected[] = {
			{"mount", Green}, {"cp", Green}, {"umount", Yellow}, {"mv", Yellow},
			{"rm", Red}, {"write2usb", Yellow}, {"w2usb", Yellow}, {"c2iso", Orange},
			{"ccd2iso", Orange}, {"mdf2iso", Orange}, {"nrg2iso", Orange},
			{"daa2iso", Orange}, {"uif2iso", Orange}, {"b5i2iso", Orange}, {"cdi2iso", Orange}, {"pdi2iso", Orange}
		};
		for (const auto& [operation, color] : expected) {
			CHECK(getOperationColor(operation) == color);
			const auto theme = getTheme();
			const auto label = std::string(color) + std::string(operation) + std::string(theme.label) + ": ";
			for (const auto& [status, statusColor] : std::initializer_list<std::pair<std::string_view, std::string_view>>{
				{"✓ ", theme.success}, {"– ", theme.warning}, {"✗ ", theme.failure}}) {
				const auto prefix = std::string(statusColor) + std::string(status);
				const auto body = std::string(theme.accent) + "image.iso\n  Diagnostic" + std::string(theme.reset);
				CHECK(formatVerboseLine(operation, prefix + body) ==
					prefix + label + std::string(statusColor) + body);
			}
			const auto diagnostic = std::string(theme.failure) + "Invalid index: '9'" + std::string(theme.reset);
			CHECK(formatVerboseLine(operation, diagnostic) ==
				std::string(theme.failure) + "✗ " + label + std::string(theme.failure) + diagnostic);
		}
		CHECK(getOperationColor("unknown") == BoldReset);
		CHECK(formatVerboseLine("mount", "").empty());
	}

	/**
	 * Exercise a chained signal, nested progress fallback and restoration without a terminal.
	 */
	/**
	 * @brief Check nested resize notification, fallback and restoration of the outer handler.
	 */
	static void checkNestedResize() {
		using Outer = ResizeChannel<ResizeOwner::Progress>;
		using Inner = ResizeChannel<ResizeOwner::Confirmation>;

		struct Restore {
			// Restore the state saved before the fixture ran.
			~Restore() {
				Inner::stop();
				Outer::stop();
			}
		} restore;

		CHECK(Outer::start());
		CHECK(!Outer::start());
		CHECK(Inner::start());
		CHECK(Outer::fd() != Inner::fd());
		Outer::drain();
		Inner::drain();
		CHECK(std::raise(posix::kSIGWINCH) == 0);
		CHECK(Inner::drain());
		CHECK(Outer::drain());
		Inner::stop();
		CHECK(Inner::fd() == -1);
		CHECK(std::raise(posix::kSIGWINCH) == 0);
		CHECK(Outer::drain());
		CHECK(!Outer::drain());
	}

	/**
	 * @brief Exercise shared text width.
	 */
	void textWidth() {
		checkNestedResize();

		constexpr std::string_view styled = "\033[31mαβ\033[0mγ";
		const auto clipped = clippedPrefix(styled, 2);
		CHECK(clipped.text.data() == styled.data());
		CHECK_EQ(clipped.text, "\033[31mαβ\033[0m");
		CHECK_EQ(clipped.width, 2u);
		CHECK_EQ(clippedPrefix(styled, 0).width, 0u);
		CHECK_EQ(clippedPrefix("\x80" "a", 1).width, 0u);
		CHECK_EQ(clippedPrefix("abc\033[31", 8).width, 3u);

		CHECK_EQ(utf8Cols("αβ日本語"), 5);
		CHECK_EQ(visibleWidth("\033[31mαβ日本語\033[0m"), 5);
		CHECK_EQ(clipToWidth("\033[31mαβ日本語\033[0m", 2), "\033[31mαβ");
		CHECK(clipToWidth("abc", 0).empty());
		CHECK_EQ(clipToWidth("\033[31mabc", 0), "\033[31m");
		CHECK_EQ(clipToWidth("αβ\033[0m", 2), "αβ\033[0m");
		for (std::size_t w = 0; w < 40; ++w) {
			CHECK(visibleWidth(clipToWidth("\033[31mαβ日本語abcdefghijklmnop\033[0m", w)) <= w);
		}
	}

	/**
	 * @brief Check the cursor movement used to return to the input row.
	 */
	static void checkPromptRewind() {
		std::ostringstream out;
		struct Redirect {
			std::streambuf* old;

			// Restore the stream buffer used before output capture.
			~Redirect() { std::cout.rdbuf(old); }
		} redirect{std::cout.rdbuf(out.rdbuf())};
		rewindToPromptRow();
		CHECK_EQ(out.str(), "\033[1A\r\033[K");
	}

	/**
	 * @brief Exercise text width edge cases.
	 */
	void textWidthEdges() {
		checkPromptRewind();

		CHECK_EQ(visibleWidth("prefix\033[31mαβ\033[0m", 6), 2);
		CHECK_EQ(visibleWidth("αβ", 1), 1); // Offset in a continuation byte.
		CHECK_EQ(visibleWidth("abc", 100), 0);
		CHECK_EQ(visibleWidth("α\033[31"), 1);
		CHECK_EQ(clipToWidth("α\033[31", 1), "α\033[31");
		CHECK_EQ(clipToWidth("\033[31m\033[0m", 0), "\033[31m\033[0m");
		CHECK(clipToWidth("", 10).empty());
		CHECK_EQ(utf8Cols("\033[0m"), 4); // Plain text does not interpret CSI.
		CHECK(tailColumns("αβ日本語", 2) == "本語");
		CHECK(tailColumns("αβ", 0).empty());
		CHECK(tailColumns("αβ", 5) == "αβ");
	}

	/**
	 * @brief Exercise USB ISO filename width and binary size formatting.
	 */
	void isoNameWidth() {
		CHECK(formatDatabaseSize(0) == "0 B");
		CHECK(formatDatabaseSize(51) == "51 B");
		CHECK(formatDatabaseSize(1023) == "1023 B");
		CHECK(formatDatabaseSize(1024) == "1 KiB");
		CHECK(formatDatabaseSize(1ULL << 20) == "1024 KiB");









		CHECK(formatFileSize(0) == "0.00 B");
		CHECK(formatFileSize(1023) == "1023.00 B");
		CHECK(formatFileSize(1024) == "1.00 KiB");
		CHECK(formatFileSize(1536) == "1.50 KiB");
		CHECK(formatFileSize(1ULL << 20) == "1.00 MiB");
		CHECK(formatFileSize(1ULL << 30) == "1.00 GiB");
		CHECK(formatFileSize(1ULL << 40) == "1.00 TiB");
		CHECK(formatFileSize(1ULL << 50) == "1.00 PiB");
		CHECK(formatFileSize(1ULL << 60) == "1.00 EiB");
		CHECK(truncateIsoName("abcdefghijk.ISO", 10) == "abcde….ISO");
		CHECK(truncateIsoName("αβγδεζηθ.iso", 9) == "αβγδ….iso");
		CHECK(truncateIsoName("abc.iso", 20) == "abc.iso");
		CHECK(truncateIsoName("abcdefghijk.iso", 0) == "abcd….iso");
		CHECK(truncateIsoName("abcdef", 2) == "abcd…");
		CHECK(truncateIsoName("abc.ISO", 2) == "abc.ISO");
	}

	/**
	 * @brief Exercise list row width.
	 */
	void rowWidth() {
		std::string row = "prefix\033[31mαβγδ\033[0m";
		fitRowToWidth(row, 6, 3);
		CHECK(row == "prefix\033[31mαβ…");
		CHECK_EQ(visibleWidth(row, 6), 3);
		row = "prefixαβ\033[0m";
		fitRowToWidth(row, 6, 2);
		CHECK(row == "prefixαβ\033[0m");
		fitRowToWidth(row, 6, 1);
		CHECK(row == "prefixαβ\033[0m");
		fitRowToWidth(row, 100, 2);
		CHECK(row == "prefixαβ\033[0m");
		row = "α\033[31mβγδ";
		fitRowToWidth(row, 0, 2);
		CHECK(row == "α\033[31m…");
		row = "prefixαβ\033[0mγ" + std::string(4096, 'z');
		fitRowToWidth(row, 6, 2);
		CHECK_EQ(row, "prefixα…");
		CHECK(fitListDirectory("αβ", 3, 6) == "αβ");
		CHECK(fitListDirectory("αβγ", 3, 6) == "γ");
		CHECK(!fitListDirectory("αβγ", 3, 5));
	}

	/**
	 * @brief Exercise themes.
	 */
	void themes() {
		using namespace UI::Palette;
		for (const auto& base : ConfigValues::base) {
			defaultColor = base;
			updateDefaultColors();
			CHECK(PromptBoldAlt == "\001" + BoldReset + "\002");
			for (const auto& theme : ConfigValues::theme) {
				globalTheme = theme;
				checkOperationColors();
				const auto c = getTheme();
				const auto usb = getWriteTheme();
				CHECK(promptColor(c.reset) == PromptBoldAlt);
				CHECK(usb.editorReset == PromptBoldAlt);
				CHECK(usb.editorPrompt == "\001" + std::string(c.prompt) + "\002");
				CHECK(usb.editorError == promptColor(c.failure));
				CHECK(promptColor(Cyan) == "\001" + std::string(Cyan) + "\002");
				for (const auto& s : ConfigValues::skin) { skin = s; CHECK(updateSkinColor() != Reset); }
			}
		}
		defaultColor = "invalid"; updateDefaultColors(); CHECK(BoldReset == White);
		skin = "invalid"; CHECK(updateSkinColor() == Reset);
		globalTheme = "original"; const auto* original = getActiveTheme();
		globalTheme = "invalid"; CHECK(getActiveTheme() == original);
		globalTheme = "original"; defaultColor = "white"; skin = "white"; updateDefaultColors(); updateSkinColor();
	}

	/**
	 * @brief Verify page boundaries and displayed item numbers.
	 */
	static void checkListPages(const auto& render, const auto& has, const std::vector<std::string>& files, std::size_t& page) {
		GlobalState::ITEMS_PER_PAGE = 2;
		auto first = render(files);
		CHECK(has(first, "alpha.iso") && has(first, "beta.iso") && !has(first, "gamma.iso"));
		CHECK(has(first, "[PgDn] Next") && !has(first, "[PgUp] Prev") && has(first, "1-2 3"));
		page = 99; auto last = render(files);
		CHECK(has(last, "gamma.iso") && !has(last, "alpha.iso") && has(last, "[PgUp] Prev") && !has(last, "[PgDn] Next"));
		GlobalState::ITEMS_PER_PAGE = 0; auto all = render(files);
		CHECK(has(all, "alpha.iso") && has(all, "gamma.iso") && !has(all, "[PgUp]") && !has(all, "[PgDn]"));
	}

	/**
	 * @brief Check visible indices and pending indicators in the filtered list.
	 */
	static void checkFilteredList(const auto& render, const auto& has, const std::vector<std::string>& files, PrintListContext& context) {
		const std::vector<std::size_t> indices{1, 2};
		const StringListView projection(files, indices);
		CHECK(&projection.window(1, 1)[0] == &files[2]);
		CHECK(projection.window(2, 0).empty());
		CHECK(&StringListView(files).window(1, 2).window(1, 1)[0] == &files[2]);

		activeFilter = FilteringState{{1, 2}, "test", false};
		auto filtered = render(StringListView(files, indices));
		CHECK(!has(filtered, "alpha.iso") && has(filtered, "beta.iso") && has(filtered, "2^") && has(filtered, "(1-2)^ 3^"));
		context.showPendingIndices = false; context.showSourceIndices = false;
		auto hidden = render(StringListView(files, indices));
		CHECK(!has(hidden, "Pending Indices") && !has(hidden, "2^") && !has(hidden, "3^"));
		auto empty = render(StringListView(files, std::vector<std::size_t>{}));
		CHECK(!has(empty, "alpha.iso") && !has(empty, "beta.iso"));
	}

	/**
	 * @brief Pin down directory shortening, mount suffixes and adjacent-space trimming.
	 */
	static void checkDisplayPaths() {
		const auto [dir, file] = extractDirectoryAndFilename(
			"/.hidden/a-b//12345678901234567/foo.iso", "compact");
		CHECK(dir == "/.hidden/a//1234567890123456");
		CHECK(file == "foo.iso");
		CHECK(extractDirectoryAndFilename("foo.iso", "compact").first.empty());

		const auto parts = parseMountPointComponents("/mnt/ISOs/name~part~hash");
		CHECK(parts == std::tuple{"/mnt/ISOs/", "name~part", "~hash"});
		CHECK(parseMountPointComponents("/mnt/ISOs/name~part~hash") == parts);
		CHECK(parseMountPointComponents("/mnt/~old/ISOs/plain") == std::tuple{"/mnt/~old/ISOs/", "plain", ""});
		CHECK(parseMountPointComponents("plain~name") == std::tuple{"plain~name", "", ""});
		CHECK(trimWhitespace(" \t a  ;  b \n") == "a ; b");
		CHECK(trimWhitespace(" \t\r\n").empty());
	}

	/** @brief Keep the full image cache intact when sorting a filtered view. */
	static void checkImageListSorting(PrintListContext& context) {
		auto& cache = imageCaches.entry(ImageFormat::Ccd).files;
		const std::vector<std::string> ordered{"/d/1.bin", "/d/2.bin", "/d/10.bin"};
		std::ostringstream out;
		struct Restore {
			std::vector<std::string>& cache;
			std::vector<std::string> saved;
			std::streambuf* old;

			// Restore both the format cache and terminal output on unwind.
			~Restore() {
				cache.swap(saved);
				std::cout.rdbuf(old);
			}
		} restore{cache, std::move(cache), std::cout.rdbuf(out.rdbuf())};

		cache = {ordered[2], ordered[0], ordered[1]};
		auto files = cache;
		bool sort = true;
		loadAndDisplayImageFiles(files, ImageFormat::Ccd, sort, false, false, context);
		CHECK(!sort && files == ordered && cache == ordered);
		files = {ordered[2], ordered[0]};
		sort = true;
		loadAndDisplayImageFiles(files, ImageFormat::Ccd, sort, true, false, context);
		CHECK(!sort && files == std::vector<std::string>({ordered[0], ordered[2]}));
		CHECK(cache == ordered);
		std::reverse(cache.begin(), cache.end());
		loadAndDisplayImageFiles(files, ImageFormat::Ccd, sort, false, true, context);
		CHECK(sort && files == cache && files.front() == ordered[2]);
	}

	/**
	 * @brief Exercise list rendering, pagination and pending indices.
	 */
	void listRendering() {
		checkDisplayPaths();

		struct Restore {
			std::size_t pageSize = GlobalState::ITEMS_PER_PAGE;
			std::optional<FilteringState> savedFilter = std::move(activeFilter);

			// Restore the state saved before the fixture ran.
			~Restore() {
				GlobalState::ITEMS_PER_PAGE = pageSize; activeFilter = std::move(savedFilter);
			}
		} restore;
		activeFilter.reset();
		const std::vector<std::string> files{"/sample/alpha.iso", "/sample/beta.iso", "/sample/gamma.iso"};
		std::vector<std::string> pending{"1-2", "3"}; bool hasPending = true;
		std::size_t page = 0; auto state = std::make_shared<RefreshState>();
		PrintListContext context{pending, hasPending, page, state}; context.clearFirst = false;
		checkImageListSorting(context);
		auto render = [&](const StringListView& view) {
			std::ostringstream out;

			struct Redirect {
				std::streambuf* old;

				// Restore the stream buffer used before output capture.
				~Redirect() {
					std::cout.rdbuf(old);
				} } redirect{std::cout.rdbuf(out.rdbuf())};

			printList(view, "ISO_FILES", "cp", context);
			return out.str();
		};
		auto has = [](const std::string& s, std::string_view text) { return s.find(text) != std::string::npos; };
		checkListPages(render, has, files, page);
		const std::vector<std::string> mixed{"/sample/β.iso", "/sample/x\033[2J\n\x7f.iso", "/sample/last.iso"};
		const auto safe = render(mixed);
		CHECK(has(safe, "β.iso") && has(safe, "last.iso"));
		CHECK(has(safe, "x\\x1B[2J\\x0A\\x7F.iso") && !has(safe, "\033[2J"));
		GlobalState::ITEMS_PER_PAGE = 2;
		context.unpaginated = true;
		const auto preview = render(files);
		CHECK(has(preview, "alpha.iso") && has(preview, "gamma.iso") && !has(preview, "[PgDn]"));
		CHECK(GlobalState::ITEMS_PER_PAGE == 2);
		context.unpaginated = false;
		page = 0;
		CHECK(!has(render(files), "gamma.iso"));
		GlobalState::ITEMS_PER_PAGE = 0;
		checkFilteredList(render, has, files, context);
	}

	/** @brief Toggle a committed filter in both directions without changing membership. */
	static void checkFilteredToggle(std::vector<std::string>& source, const std::string& operation) {
		const std::vector<std::string> byPath{"/a/game10.iso", "/b/game2.iso", "/c/other.iso", "/z/Game2.iso"};
		struct Restore {
			std::vector<std::string>& source;
			std::vector<std::string> saved;
			std::optional<FilteringState> filter;
			~Restore() { source.swap(saved); activeFilter = std::move(filter); }
		} restore{source, source, activeFilter};
		source = byPath;
		ScopedOverride modeGuard(displayConfig::toggleNamesOnly, false);
		activeFilter = FilteringState{{0, 1}, "saved", false};
		std::vector<std::string> files{byPath[0], byPath[1]};
		std::size_t total = 1, page = 0;
		bool filtered = true, redraw = false, sort = false;
		for (bool namesOnly : {true, false}) {
			CHECK(processPaginationHelpAndDisplay("*", {total, page}, filtered, redraw,
				operation, sort, nullptr, files));
			CHECK(displayConfig::toggleNamesOnly == namesOnly);
			CHECK(filtered && redraw && !sort);
			CHECK(files == (namesOnly ? std::vector<std::string>{byPath[1], byPath[0]}
				: std::vector<std::string>{byPath[0], byPath[1]}));
			CHECK(activeFilter->query == "saved" && !activeFilter->namesOnly);
			CHECK(activeFilter->originalIndices.size() == files.size());
			for (std::size_t i = 0; i < files.size(); ++i) {
				CHECK(source.at(activeFilter->originalIndices[i]) == files[i]);
			}
		}
	}

	/**
	 * @brief Exercise pagination command boundaries and jumps.
	 */
	void paginationCommands() {
		checkFilteredToggle(isoListStore.mutableView(), "cp");
		checkFilteredToggle(imageCaches.entry(ImageFormat::Ccd).files, "ccd2iso");

		std::size_t total = 3, page = 0;
		bool filtered = false, redraw = false, sort = false;
		std::vector<std::string> files;
		auto command = [&](const std::string& cmd) {
			redraw = false;
			return processPaginationHelpAndDisplay(cmd, PaginationPosition{total, page},
				filtered, redraw, "cp", sort, nullptr, files);
		};
		struct PageCase {
			const char* input;
			std::size_t total;
			std::size_t expectedPage;
			bool handled;
			bool expectedRedraw;
		};
		const PageCase cases[] = {
			{"PgUp", 3, 0, true, true},
			{"PgDn", 3, 1, true, true},
			{"PgDn", 3, 2, true, true},
			{"PgDn", 3, 2, true, true},
			{"g1", 3, 0, true, true},
			{"g2x", 3, 1, true, true},
			{"g3", 3, 2, true, true},
			{"g0", 3, 2, true, false},
			{"g4", 3, 2, true, false},
			{"g999999999999999999999999", 3, 2, true, false},
			{"1 2", 3, 2, false, false},
			{"PgDn", 1, 0, true, true},
			{"PgDn", 0, 0, true, true},
			{"g1", 0, 0, true, false},
		};
		for (const auto& test : cases) {
			total = test.total;
			try {
				CHECK(command(test.input) == test.handled);
				CHECK(page == test.expectedPage);
				CHECK(redraw == test.expectedRedraw);
			} catch (const std::exception& e) {
				throw std::runtime_error(std::string(test.input) + ": " + e.what());
			}
		}
	}
} // namespace isocmd_tests
