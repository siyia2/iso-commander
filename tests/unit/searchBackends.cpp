// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file searchBackends.cpp
 * @brief Regression tests for ISO traversal, legacy image discovery and cache updates.
 */

#include "../common/testHarness.h"

import isocmd.backend.infra.cancellation;
import isocmd.backend.search.images.cache;
import isocmd.backend.search.images.discovery;
import isocmd.backend.search.isoTraversal;
import isocmd.backend.search.reporting;
import isocmd.backend.text.strings;
import isocmd.backend.converters.shared.imageFormat;

namespace isocmd_tests {
	namespace {
		using Kind = ImageFormat;

		/** @brief Check exact alias filtering and empty versus populated discovery destinations. */
		void testConversionInputs() {
			const std::unordered_set<std::string> selected{"img", "bwi"};
			CHECK(classifyImagePath("/data.v1/a.iMg", &selected) == Kind::Ccd);
			CHECK(classifyImagePath("/data.v1/b.BwI", &selected) == Kind::B5i);
			CHECK(!classifyImagePath("/a.BIN", &selected));
			CHECK(!classifyImagePath("/a.B5I", &selected));
			CHECK(!classifyImagePath("folder.bin/.img"));
			CHECK(!classifyImagePath("folder.img/file"));
			CHECK(!classifyImagePath("file.ccd"));
			CHECK(!classifyImagePath("b.bwi", &selected, Kind::Ccd));

			std::unordered_set<std::string> files;
			mergeImagePaths(files, {"a.img", "b.bin"});
			CHECK(files == std::unordered_set<std::string>({"a.img", "b.bin"}));
			mergeImagePaths(files, {"b.bin", "c.bwi"});
			mergeImagePaths(files, {});
			CHECK(files == std::unordered_set<std::string>({"a.img", "b.bin", "c.bwi"}));
		}

		/** @brief Preserve filesystem extension semantics and case-insensitive matching. */
		void testExtensionMatching() {
			for (const std::string_view path : {"", ".", "..", "...", ".iso", "a.ISO",
				".hidden.ISO", "dir.iso/file", "dir.iso/file.", "dir.iso/.iso", "a.iso/",
				"/a/b.tar.gz", "a..iso", "a.iso.extra", "//a.ISO", "a.verylongextension"}) {
				const auto expected = fs::path(path).extension().string();
				CHECK(filenameExtension(path) == expected);
				const bool iso = expected == ".iso" || expected == ".ISO";
				CHECK(matchesExtension(filenameExtension(path), ".iso") == iso);
			}
		}

		struct SearchCacheRestore {
			bool cancelled = GlobalState::g_operationCancelled.exchange(false);
			std::array<std::vector<std::string>, 8> saved;

			/**
			 * @brief Save the image cache state before discovery tests.
			 */
			SearchCacheRestore() {
				for (std::size_t i = 0; i < saved.size(); ++i) {
					saved[i].swap(imageCaches.entry(static_cast<Kind>(i)).files);
				}
			}

			/**
			 * @brief Restore cached paths after the search fixture finishes.
			 */
			~SearchCacheRestore() {
				for (std::size_t i = 0; i < saved.size(); ++i) {
					saved[i].swap(imageCaches.entry(static_cast<Kind>(i)).files);
				}
				GlobalState::g_operationCancelled.store(cancelled);
			}
		};

		struct SearchBackendFixture {
			SearchCacheRestore restore;
			TempDir tmp;
			const fs::path nested = tmp.path / "nested";
			const std::string missing = (tmp.path / "missing").string();
			const std::array<std::pair<Kind, std::vector<std::string>>, 8> formats{{
				{Kind::Ccd, {"a.BIN", "b.IMG"}},
				{Kind::Mdf, {"a.MDF"}},
				{Kind::Nrg, {"a.NRG"}},
				{Kind::Daa, {"a.DAA", "b.GBI"}},
				{Kind::Uif, {"a.UIF"}},
				{Kind::B5i, {"a.B5I", "b.BWI"}},
				{Kind::Cdi, {"a.CDI"}},
				{Kind::Pdi, {"a.PDI"}},
			}};
			std::size_t count = 0;
			std::vector<std::size_t> progress;
			std::vector<std::pair<std::string, std::string>> errors;
			std::size_t cancellations = 0;
			std::mutex eventsMutex;
			const SearchCallbacks callbacks{
				.progress = [this](std::size_t value) {
					std::lock_guard lock(eventsMutex); progress.push_back(value);
				},
				.error = [this](std::string_view path, std::string_view detail) {
					std::lock_guard lock(eventsMutex); errors.emplace_back(path, detail);
				},
				.cancelled = [this] { std::lock_guard lock(eventsMutex); ++cancellations; },
			};
			std::atomic<std::size_t> total{0};
			std::unordered_set<std::string> discovered;
			int oldSize = -1;

			/**
			 * @brief Create a directory tree with supported and unrelated image files.
			 */
			SearchBackendFixture() {
				fs::create_directory(nested);
				for (const auto& [kind, names] : formats) {
					for (const auto& name : names) { writeFile(nested / name, "image"); ++count; }
				}
				writeFile(tmp.path / "a.ISO", "iso"); ++count;
				writeFile(tmp.path / "ignore.mds", "descriptor"); ++count;
				writeFile(tmp.path / "ignore.ccd", "descriptor"); ++count;
				for (int i = 0; i < 100; ++i) { writeFile(tmp.path / (std::to_string(i) + ".txt"), "x"); ++count; }
			}

			/**
			 * @brief Clear the scan counters and captured callback events.
			 */
			void resetScan() {
				progress.clear(); total = 0; discovered.clear();
			}
		};

		/**
		 * @brief Compare discovered image paths with the fixtures for each supported format.
		 */
		void testImageFormatDiscovery(SearchBackendFixture& f) {
			const std::vector<std::string> paths{f.tmp.path.string(), f.nested.string(), f.tmp.path.string() + "/."};
			for (const auto& [kind, names] : f.formats) {
				std::unordered_set<std::string> expected;
				for (const auto& name : names) {
					expected.insert((f.nested / name).string());
				}
				f.resetScan();
				const auto cache = discoverAndCacheImageFiles(paths, f.discovered, f.oldSize, kind, f.callbacks, f.total);
				CHECK(f.oldSize == 0 && f.discovered == expected && f.total == f.count);
				CHECK(std::unordered_set<std::string>(cache.begin(), cache.end()) == expected);
				CHECK(f.progress == std::vector<std::size_t>({100, f.count}));
				f.resetScan();
				CHECK(discoverAndCacheImageFiles(paths, f.discovered, f.oldSize, kind, f.callbacks, f.total) == cache);
				CHECK(f.oldSize == static_cast<int>(names.size()) && f.discovered.empty() && f.total == f.count);
			}
			CHECK(f.errors.empty() && f.cancellations == 0);
			f.resetScan();
			CHECK(discoverAndCacheImageFiles({}, f.discovered, f.oldSize, Kind::Uif, f.callbacks, f.total).size() == 1);
			CHECK(f.progress.empty() && f.total == 0 && f.oldSize == 1);
		}

		/** @brief Split sets retain physical cache rows but group selected members into one conversion job. */
		void testSplitDiscovery() {
			SearchCacheRestore restore;
			TempDir tmp;
			const auto cue = (tmp.path / "disc.cue").string();
			const auto first = (tmp.path / "track one.bin").string();
			const auto other = (tmp.path / "two.bin").string();
			writeFile(first, std::string(2048, 'a'));
			writeFile(other, std::string(2352, 'b'));
			writeFile(cue, "FILE \"track one.bin\" BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n"
				"FILE two.bin BINARY\nTRACK 02 AUDIO\nINDEX 01 00:00:00\n");
			const std::vector<std::string> roots{tmp.path.string()};
			const std::unordered_set<std::string> expected{cue};
			CHECK(discoverImageFiles(roots, 0, {}, {"bin"}) == expected);
			CHECK(discoverImageFiles(roots, 0, {}, {"img"}).empty());
			std::unordered_set<std::string> files{other};
			groupImageOperands(files);
			CHECK(files == expected);
			imageCaches.entry(Kind::Ccd).files.push_back(first);
			int old = 0;
			std::atomic<std::size_t> total{0};
			for (unsigned i = 0; i < 2; ++i) {
				files.clear();
				const auto cache = discoverAndCacheImageFiles(roots, files, old, Kind::Ccd, {}, total);
				CHECK(cache == (std::vector<std::string>{first, other}));
				CHECK(old == 1 + static_cast<int>(i));
				CHECK(files == (i == 0 ? std::unordered_set<std::string>{other} : std::unordered_set<std::string>{}));
				files = {first, other};
				groupImageOperands(files, Kind::Ccd);
				CHECK(files == expected);
			}
		}

		/** @brief Numbered physical chunks remain discoverable without listing their descriptor. */
		void testNumberedDiscovery() {
			SearchCacheRestore restore;
			TempDir tmp;
			const auto ccd = (tmp.path / "disc.ccd").string();
			const auto first = (tmp.path / "disc.img.001").string();
			const auto other = (tmp.path / "disc.img.002").string();
			writeFile(first, std::string(2352, 'a'));
			writeFile(other, std::string(2352, 'b'));
			writeFile(ccd, "[CloneCD]\nVersion=3\n[TRACK 1]\nMODE=1\nINDEX 1=0\n");
			const std::vector<std::string> roots{tmp.path.string()};
			const std::unordered_set<std::string> physical{first, other}, logical{ccd};
			std::unordered_set<std::string> files;
			int old = 0;
			std::atomic<std::size_t> total{0};
			const auto cache = discoverAndCacheImageFiles(roots, files, old, Kind::Ccd, {}, total);
			CHECK(std::unordered_set<std::string>(cache.begin(), cache.end()) == physical);
			CHECK(files == physical);
			files = {other};
			groupImageOperands(files, Kind::Ccd);
			CHECK(files == logical);
			CHECK(discoverImageFiles(roots, 0, {}, {"img"}) == logical);
		}

		/** @brief Uncached conversion scans see all supported files without changing interactive caches. */
		void testUncachedImageDiscovery() {
			SearchBackendFixture f;
			std::unordered_set<std::string> expected;
			for (const auto& [kind, names] : f.formats) {
				for (const auto& name : names) {
					expected.insert((f.nested / name).string());
				}
			}
			const auto cached = (f.nested / "a.BIN").string();
			imageCaches.entry(Kind::Ccd).files.push_back(cached);
			const std::vector<std::string> roots{f.tmp.path.string()};
			CHECK(discoverImageFiles(roots, 0, {}).empty());
			CHECK(discoverImageFiles(roots, 1, {}) == expected);
			CHECK(discoverImageFiles(roots, 1, {}, {"bin", "gbi", "bwi"}) ==
				(std::unordered_set<std::string>{cached, (f.nested / "b.GBI").string(),
					(f.nested / "b.BWI").string()}));
			CHECK(discoverImageFiles(roots, 1, {}, {"img"}) ==
				(std::unordered_set<std::string>{(f.nested / "b.IMG").string()}));
			CHECK(discoverImageFiles({roots.front(), f.nested.string()}, 0, {}) == expected);
			const auto mixed = (f.nested / "mixed.b5I").string();
			writeFile(mixed, "image");
			writeFile(f.nested / ".b5i", "hidden");
			CHECK(discoverImageFiles(roots, 1, {}, {"b5i", "ccd", "txt"}) ==
				(std::unordered_set<std::string>{mixed, (f.nested / "a.B5I").string()}));
			CHECK(imageCaches.entry(Kind::Ccd).files == std::vector<std::string>{cached});
			CHECK(imageCaches.entry(Kind::Mdf).files.empty());
			GlobalState::g_operationCancelled.store(true);
			CHECK(discoverImageFiles(roots, -1, {}).empty());
		}

		/**
		 * @brief Eliminates covered nested roots even when siblings interleave.
		 */
		void testInterleavedNestedPaths() {
			SearchCacheRestore restore;
			TempDir tmp;
			const auto parent = tmp.path / "images";
			const auto nested = parent / "nested";
			const auto deep = nested / "deep";
			const auto sibling = tmp.path / "images-backup";
			const auto prefix = tmp.path / "images2";
			std::unordered_set<std::string> expected;
			for (const auto& dir : {parent, nested, deep, sibling, prefix}) {
				fs::create_directories(dir);
				const auto image = dir / "disc.mdf";
				writeFile(image, "image");
				expected.insert(image.string());
			}
			const std::vector<std::string> paths{
				deep.string(), sibling.string(), parent.string() + "/.",
				prefix.string(), nested.string(), parent.string(), nested.string() + "/"
			};
			std::unordered_set<std::string> discovered;
			std::atomic<std::size_t> total{0};
			int oldSize = -1;
			const auto cache = discoverAndCacheImageFiles(paths, discovered, oldSize, Kind::Mdf, {}, total);
			CHECK(oldSize == 0 && total == expected.size());
			CHECK(discovered == expected);
			CHECK(std::unordered_set<std::string>(cache.begin(), cache.end()) == expected);
		}

		/**
		 * @brief Explicit symlink roots and descendants remain searchable.
		 */
		void testExplicitSymlinkPaths() {
			SearchCacheRestore restore;
			TempDir tmp;
			const auto parent = tmp.path / "images";
			const auto sibling = tmp.path / "images-backup";
			const auto target = tmp.path / "target";
			fs::create_directories(parent);
			fs::create_directories(sibling);
			fs::create_directories(target / "deep");
			fs::create_directory_symlink(target, parent / "linked");
			fs::create_symlink(target / "another.mdf", parent / "alias.mdf");
			fs::create_symlink("loop.mdf", parent / "loop.mdf");
			fs::create_symlink("missing", parent / "broken.mdf");
			writeFile(parent / "normal.mdf", "image");
			writeFile(target / "another.mdf", "image");
			writeFile(target / "deep" / "third.mdf", "image");
			std::unordered_set<std::string> discovered;
			std::atomic<std::size_t> total{0};
			int oldSize = -1;
			const auto cache = discoverAndCacheImageFiles(
				{parent.string(), sibling.string(), (parent / "linked").string(),
					(parent / "linked" / "deep").string()}, discovered, oldSize, Kind::Mdf, {}, total);
			const std::unordered_set<std::string> expected{
				(parent / "normal.mdf").string(), (parent / "linked" / "another.mdf").string(),
				(parent / "linked" / "deep" / "third.mdf").string()};
			CHECK(discovered == expected && cache.size() == expected.size() && total == expected.size());
		}

		/**
		 * @brief Worker node merges retain existing entries and reject duplicate paths.
		 */
		void testWorkerMergeDeduplication() {
			SearchCacheRestore restore;
			TempDir tmp;
			const auto first = tmp.path / "first", second = tmp.path / "second";
			fs::create_directories(first);
			fs::create_directories(second);
			const auto a = first / "a.mdf", b = second / "b.mdf";
			writeFile(a, "image");
			writeFile(b, "image");
			std::unordered_set<std::string> discovered{a.string()};
			const std::unordered_set<std::string> expected{a.string(), b.string()};
			std::atomic<std::size_t> total{0};
			int oldSize = -1;
			const auto cache = discoverAndCacheImageFiles(
				{first.string(), second.string()}, discovered, oldSize, Kind::Mdf, {}, total);
			CHECK(oldSize == 0 && total == 2);
			CHECK(discovered == expected && cache.size() == expected.size());
			CHECK(std::unordered_set<std::string>(cache.begin(), cache.end()) == expected);
		}

		/**
		 * @brief All directory tasks use the same pre-scan cache despite live cache changes.
		 */
		void testSharedCacheSnapshot() {
			SearchCacheRestore restore;
			TempDir tmp;
			const auto first = tmp.path / "first", second = tmp.path / "second";
			std::unordered_set<std::string> expected;
			auto& entry = imageCaches.entry(Kind::Mdf);
			for (const auto& dir : {first, second}) {
				fs::create_directories(dir);
				const auto cached = dir / "cached.mdf", fresh = dir / "fresh.mdf";
				writeFile(cached, "image");
				writeFile(fresh, "image");
				entry.files.push_back(cached.string());
				expected.insert(fresh.string());
				for (int i = 0; i < 98; ++i) {
					writeFile(dir / (std::to_string(i) + ".txt"), "x");
				}
			}
			std::once_flag changed;
			const SearchCallbacks callbacks{.progress = [&](std::size_t) {
				std::call_once(changed, [&] {
					std::lock_guard lock(entry.mutex);
					// Simulate removal of old cache entries and insertion of a new one.
					entry.files = {(first / "fresh.mdf").string()};
				});
			}};
			std::unordered_set<std::string> discovered;
			std::atomic<std::size_t> total{0};
			int oldSize = -1;
			const auto cache = discoverAndCacheImageFiles(
				{first.string(), second.string()}, discovered, oldSize, Kind::Mdf, callbacks, total);
			CHECK(oldSize == 2 && total == 200);
			CHECK(discovered == expected && cache.size() == expected.size());
			CHECK(std::unordered_set<std::string>(cache.begin(), cache.end()) == expected);
		}

		/**
		 * @brief Discards partial discoveries on cancellation and permits a clean retry.
		 */
		void testCancelledImageSearch(Kind kind, std::string_view extension) {
			SearchCacheRestore restore;
			TempDir tmp;
			const auto root = tmp.path / "images";
			fs::create_directory(root);
			const auto cached = (tmp.path / ("cached" + std::string(extension))).string();
			writeFile(cached, "image");
			auto& entry = imageCaches.entry(kind);
			entry.files = {cached};
			std::unordered_set<std::string> expected;
			for (int i = 0; i < 150; ++i) {
				const auto path = root / (std::to_string(i) + std::string(extension));
				writeFile(path, "image");
				expected.insert(path.string());
			}
			const std::vector<std::string> paths{root.string()};
			std::unordered_set<std::string> discovered;
			std::atomic<std::size_t> total{0};
			int oldSize = -1;
			// Interrupt during traversal and again at final progress, before cache commit.
			for (const std::size_t cancelAt : {100u, 150u}) {
				const SearchCallbacks callbacks{.progress = [cancelAt](std::size_t count) {
					if (count >= cancelAt) {
						GlobalState::g_operationCancelled.store(true);
					}
				}};
				const auto cache = discoverAndCacheImageFiles(paths, discovered, oldSize, kind, callbacks, total);
				CHECK(GlobalState::g_operationCancelled.load());
				CHECK(total == cancelAt && oldSize == 1);
				CHECK(discovered.empty());
				CHECK(cache == std::vector<std::string>{cached});
				CHECK(entry.files == cache);
				GlobalState::g_operationCancelled.store(false);
				total = 0;
			}
			const auto cache = discoverAndCacheImageFiles(paths, discovered, oldSize, kind, {}, total);
			CHECK(total == expected.size() && oldSize == 1 && discovered == expected);
			expected.insert(cached);
			CHECK(cache.size() == expected.size());
			CHECK(std::unordered_set<std::string>(cache.begin(), cache.end()) == expected);
			CHECK(entry.files == cache);
		}

		/**
		 * @brief Check traversal error, progress and cancellation callbacks.
		 */
		void testImageSearchNotifications(SearchBackendFixture& f) {
			discoverAndCacheImageFiles({f.missing}, f.discovered, f.oldSize, Kind::Uif, f.callbacks, f.total);
			CHECK(f.errors.size() == 1 && f.errors.front().first == f.missing && !f.errors.front().second.empty());
			CHECK(f.progress == std::vector<std::size_t>({0}));
			f.errors.clear(); f.progress.clear();
			GlobalState::g_operationCancelled.store(true);
			discoverAndCacheImageFiles({f.tmp.path.string()}, f.discovered, f.oldSize, Kind::Uif, f.callbacks, f.total);
			CHECK(f.cancellations == 1 && f.discovered.empty() && f.total == 0 && f.errors.empty());
			CHECK(GlobalState::g_operationCancelled.load());
			GlobalState::g_operationCancelled.store(false);
		}

		/**
		 * @brief Counts worker tails across different directories and moves full ISO batches.
		 */
		void testBatchedTraversalCounts() {
			TempDir tmp;
			const auto first = tmp.path / "first", second = tmp.path / "second";
			fs::create_directories(first);
			fs::create_directories(second);
			std::unordered_set<std::string> expected;
			for (const auto& dir : {first, second}) {
				for (int i = 0; i < 157; ++i) {
					const auto path = dir / (std::to_string(i) + ".iso");
					writeFile(path, "iso");
					expected.insert(path.string());
				}
			}
			std::atomic<std::size_t> total{0};
			std::vector<std::string> files;
			std::vector<std::size_t> progress;
			std::mutex filesMutex, eventsMutex;
			const SearchCallbacks callbacks{.progress = [&](std::size_t count) {
				std::lock_guard lock(eventsMutex);
				progress.push_back(count);
			}};
			{
				std::jthread a([&] { discoverIsoFiles(first, files, total, filesMutex, -1, true, callbacks); });
				std::jthread b([&] { discoverIsoFiles(second, files, total, filesMutex, -1, true, callbacks); });
			}
			CHECK(total == expected.size() && files.size() == expected.size());
			CHECK(std::unordered_set<std::string>(files.begin(), files.end()) == expected);
			std::sort(progress.begin(), progress.end());
			CHECK(progress == std::vector<std::size_t>({100, 200, 300}));
		}

		/** @brief Check both searches with the failing sibling before or after the explicit child. */
		void testSearchTraversalParity(bool failFirst) {
			TempDir tmp;
			fs::create_directory(tmp.path/"a");
			fs::create_directory(tmp.path/"b");
			auto it = fs::directory_iterator(tmp.path);
			const auto first = it->path();
			const auto second = (++it)->path();
			const auto& child = failFirst ? second : first;
			fs::permissions(failFirst ? first : second, fs::perms::none);
			writeFile(child/"disc.iso", "iso");
			writeFile(child/"disc.mdf", "mdf");
			std::vector<std::string> roots{tmp.path.string(), child.string(), child.string()};
			std::vector<std::string> files, errors;
			std::atomic<std::size_t> total{0};
			const SearchCallbacks callbacks{.error = [&](std::string_view root, std::string_view detail) {
				errors.emplace_back(std::string(root) + " - " + std::string(detail));
			}};
			discoverIsoPaths(roots, files, total, callbacks);
			CHECK(files == std::vector<std::string>{(child/"disc.iso").string()});
			CHECK(total == 2 && errors.size() == 1 && errors.front().starts_with(tmp.path.string() + " - "));
			const auto expected = std::exchange(errors, std::vector<std::string>{});
			std::unordered_set<std::string> images;
			int previous = 0;
			total = 0;
			discoverAndCacheImageFiles(roots, images, previous, Kind::Mdf, callbacks, total);
			CHECK(total == 2 && errors == expected);
			CHECK(images == std::unordered_set<std::string>{(child/"disc.mdf").string()});
			fs::permissions(failFirst ? first : second, fs::perms::owner_all);
			imageCaches.erasePath(Kind::Mdf, (child/"disc.mdf").string());
		}

		/** @brief Keep both full batches and pending matches on a later traversal error. */
		void testPartialIsoTraversal() {
			for (std::size_t count : {99, 100, 101}) {
				TempDir tmp;
				fs::create_directory(tmp.path / "a");
				fs::create_directory(tmp.path / "b");
				// Use the filesystem's enumeration order without assuming alphabetical names.
				auto it = fs::directory_iterator(tmp.path);
				const auto first = it->path();
				const auto second = (++it)->path();
				fs::permissions(second, fs::perms::none);
				std::unordered_set<std::string> expected;
				for (std::size_t i = 0; i < count; ++i) {
					const auto path = first / (std::to_string(i) + ".iso");
					writeFile(path, "iso");
					expected.insert(path.string());
				}
				for (bool details : {false, true}) {
					std::vector<std::string> files;
					std::atomic<std::size_t> total{0};
					std::mutex mutex;
					int errors = 0;
					const SearchCallbacks callbacks{.error = [&](auto, auto) { ++errors; }};
					discoverIsoFiles(tmp.path, files, total, mutex, -1, details, callbacks);
					CHECK(files.size() == count);
					CHECK(std::unordered_set<std::string>(files.begin(), files.end()) == expected);
					CHECK(total == (details ? count : 0));
					CHECK(errors == (details ? 1 : 0));
				}
				fs::permissions(second, fs::perms::owner_all);
			}
		}

		/**
		 * @brief Check which ISO paths are discovered at each permitted depth.
		 */
		void testIsoTraversal(SearchBackendFixture& f) {
			std::vector<std::string> isoFiles;
			std::mutex filesMutex;
			f.progress.clear(); f.total = 0;
			discoverIsoFiles(f.tmp.path, isoFiles, f.total, filesMutex, -1, true, f.callbacks);
			CHECK(isoFiles == std::vector<std::string>{(f.tmp.path / "a.ISO").string()});
			CHECK(f.total == f.count && f.progress == std::vector<std::size_t>({100}));
			isoFiles.clear(); f.progress.clear(); f.total = 0;
			discoverIsoFiles(f.tmp.path, isoFiles, f.total, filesMutex, -1, false);
			CHECK(isoFiles.size() == 1 && f.total == 0 && f.progress.empty());
			discoverIsoFiles(f.missing, isoFiles, f.total, filesMutex, -1, false, f.callbacks);
			CHECK(f.errors.empty());
			discoverIsoFiles(f.missing, isoFiles, f.total, filesMutex, -1, true, f.callbacks);
			CHECK(f.errors.size() == 1 && f.errors.front().first == f.missing && !f.errors.front().second.empty());
			isoFiles.clear();
			GlobalState::g_operationCancelled.store(true);
			discoverIsoFiles(f.tmp.path, isoFiles, f.total, filesMutex, -1, false, f.callbacks);
			CHECK(isoFiles.empty() && f.cancellations == 2 && f.total == 0);
		}

		/**
		 * @brief Check that each format owns its expected set of cached image paths.
		 */
		void testCacheOwnership(SearchBackendFixture& f) {
			auto& cache = imageCaches.entry(Kind::Ccd);
			const auto paths = imageCaches.lookupSnapshot(Kind::Ccd);
			CHECK(paths.size() == 2);
			const auto removed = (f.nested / "a.BIN").string();
			imageCaches.erasePath(Kind::Ccd, removed);
			imageCaches.erasePath(Kind::Ccd, removed);
			CHECK(!imageCaches.lookupSnapshot(Kind::Ccd).contains(removed));
			CHECK(cache.files.size() == 1 && paths.contains(removed));
			CHECK(imageCaches.lookupSnapshot(Kind::Uif).size() == 1);
		}
	} // namespace

	/**
	 * @brief Exercise headless search backends and notifications.
	 */
	void searchBackends() {
		testConversionInputs();
		testSplitDiscovery();
		testNumberedDiscovery();
		testExtensionMatching();
		testUncachedImageDiscovery();
		testInterleavedNestedPaths();
		testExplicitSymlinkPaths();
		testWorkerMergeDeduplication();
		testSharedCacheSnapshot();
		SearchBackendFixture fixture;
		for (const auto& [kind, names] : fixture.formats) {
			testCancelledImageSearch(kind, fs::path(names.front()).extension().string());
		}
		testBatchedTraversalCounts();
		testPartialIsoTraversal();
		testSearchTraversalParity(true);
		testSearchTraversalParity(false);
		testImageFormatDiscovery(fixture);
		testImageSearchNotifications(fixture);
		testIsoTraversal(fixture);
		testCacheOwnership(fixture);
	}
} // namespace isocmd_tests
