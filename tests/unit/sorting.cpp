// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file sorting.cpp
 * @brief Checks natural ordering, sort modes and list views.
 */

#include "../common/testHarness.h"

import isocmd.frontend.tui.list.resort;
import isocmd.backend.search.images.cache;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.database.isoList;
import isocmd.backend.threadpool.threadCaps;
import isocmd.backend.threadpool.threadpool;
import isocmd.backend.infra.scopeGuards;
import isocmd.backend.config.display;
import isocmd.frontend.tui.list.view;
import isocmd.backend.text.sort;

namespace isocmd_tests {
	/**
	 * @brief Check the mapping between image formats, extensions and conversion operations.
	 */
	static void checkConversionFormats() {
		constexpr std::string_view keys[]{"bin", "daa", "mdf", "nrg", "uif", "b5i", "cdi", "pdi"};
		constexpr ImageFormat expected[]{ImageFormat::Ccd, ImageFormat::Daa, ImageFormat::Mdf,
			ImageFormat::Nrg, ImageFormat::Uif, ImageFormat::B5i,
			ImageFormat::Cdi, ImageFormat::Pdi};
		CHECK(std::size(imageFormats) == std::size(keys));
		for (std::size_t i = 0; i < std::size(keys); ++i) {
			CHECK(imageFormats[i].key == keys[i]);
			CHECK(imageFormatForKey(keys[i]) == expected[i]);
			CHECK(conversionFormat(keys[i]) == expected[i]);
			CHECK(imageInfo(expected[i]).key == keys[i]);
		}
		CHECK(!conversionFormat("ccd"));
		CHECK(conversionFormat("img") == ImageFormat::Ccd);
		CHECK(conversionFormat("bwi") == ImageFormat::B5i);
		CHECK(conversionFormat("gbi") == ImageFormat::Daa);
		for (auto key : {"ccd", "img", "bwi", "gbi"}) {
			CHECK(!imageInfoForKey(key));
		}
		for (auto key : {"", ".img", "iso", "unknown"}) {
			CHECK(!conversionFormat(key));
		}
	}

	/**
	 * @brief Supported modes resolve to distinct entries; unknown modes do not resolve.
	 */
	static void checkImageCacheMapping() {
		using Kind = ImageFormat;
		const std::array<std::pair<std::string_view, Kind>, 8> mappings{{
			{"bin", Kind::Ccd}, {"mdf", Kind::Mdf}, {"nrg", Kind::Nrg},
			{"daa", Kind::Daa}, {"uif", Kind::Uif}, {"b5i", Kind::B5i},
			{"cdi", Kind::Cdi}, {"pdi", Kind::Pdi}
		}};
		for (std::size_t i = 0; i < mappings.size(); ++i) {
			const auto [mode, kind] = mappings[i];
			CHECK(ImageCacheStore::kindFor(mode) == kind);
			auto& entry = imageCaches.entry(kind);
			for (std::size_t j = 0; j < i; ++j) {
				auto& other = imageCaches.entry(mappings[j].second);
				CHECK(&entry.files != &other.files);
				CHECK(&entry.mutex != &other.mutex);
			}
		}
		for (const std::string_view mode : {"", "img", "gbi", "bwi", "iso", "unknown"}) {
			CHECK(!ImageCacheStore::kindFor(mode));
		}
	}

	/** @brief Directory shortcuts must preserve full natural ordering across chunk boundaries. */
	static void checkSharedDirectories() {
		std::vector<std::string> paths;
		for (int i = 2100; i > 0; --i) {
			paths.push_back("/media/set9/disc1" + std::to_string(i) + "/part02.iso");
		}
		paths.push_back("/media/set9/disc1");
		paths.push_back("/media/set9/disc100/part2.iso");
		paths.push_back("/media/set9/disc100/Part2.iso");
		auto expected = paths;
		std::sort(expected.begin(), expected.end(), [](const auto& a, const auto& b) {
			return naturalCompare(a, b) < 0;
		});
		sortFilesCaseInsensitive(paths);
		CHECK(paths == expected);
		paths.push_back("");
		paths.push_back("relative.iso");
		sortFilesCaseInsensitive(paths);
		CHECK(paths.front().empty());
		CHECK(paths.back() == "relative.iso");
	}

	/**
	 * @brief A display toggle can refresh caches while the ordinary sorting slot is busy.
	 */
	static void checkToggleScheduling() {
		if (getStaticThreadPool().threadCount() == 1) {
			sortAfterFilenamesOnlyFlag();
			return;
		}
		// Hold the only ordinary sorting slot while refreshing the caches.
		std::promise<void> release;
		auto gate = release.get_future();
		std::promise<void> started;
		auto occupied = std::async(std::launch::async, [&] {
			runSortJobs(1, [&](std::size_t) {
				started.set_value();
				gate.wait_for(std::chrono::seconds(10));
			});
		});
		started.get_future().wait();
		auto refresh = std::async(std::launch::async, sortAfterFilenamesOnlyFlag);
		const auto status = refresh.wait_for(std::chrono::seconds(5));
		release.set_value();
		occupied.get();
		refresh.get();
		CHECK(status == std::future_status::ready);
	}

	/**
	 * @brief Empty caches remain empty while populated caches are re-sorted.
	 */
	static void checkCacheSorting() {
		ScopedOverride<std::size_t> limit(GlobalThreadCaps::SORT_THREAD_CAP, 1);
		const std::array caches{
			&isoListStore.mutableView(), &imageCaches.entry(ImageFormat::Ccd).files,
			&imageCaches.entry(ImageFormat::Mdf).files, &imageCaches.entry(ImageFormat::Nrg).files,
			&imageCaches.entry(ImageFormat::Daa).files, &imageCaches.entry(ImageFormat::Uif).files,
			&imageCaches.entry(ImageFormat::B5i).files, &imageCaches.entry(ImageFormat::Cdi).files,
			&imageCaches.entry(ImageFormat::Pdi).files
		};
		struct RestoreCaches {
			decltype(caches)& targets;
			std::array<std::vector<std::string>, 9> saved;
			bool namesOnly = displayConfig::toggleNamesOnly;

			// Restore the global file lists after cache sorting tests.
			~RestoreCaches() {
				for (std::size_t i = 0; i < targets.size(); ++i) {
					targets[i]->swap(saved[i]);
					if (i) imageCaches.entry(static_cast<ImageFormat>(i - 1)).sortedNamesOnly.reset();
				}
				displayConfig::toggleNamesOnly = namesOnly;
			}
		} restore{caches, {}};
		for (std::size_t i = 0; i < caches.size(); ++i) {
			caches[i]->swap(restore.saved[i]);
		}
		sortAfterFilenamesOnlyFlag();
		for (auto* cache : caches) {
			CHECK(cache->empty());
		}
		const std::vector<std::string> unsorted{"/a/disk10.iso", "/z/disk2.iso", "/b/disk1.iso"};
		for (std::size_t i = 0; i < caches.size(); i += 2) {
			*caches[i] = unsorted;
		}
		displayConfig::toggleNamesOnly = true;
		checkToggleScheduling();
		const std::vector<std::string> byName{"/b/disk1.iso", "/z/disk2.iso", "/a/disk10.iso"};
		for (std::size_t i = 0; i < caches.size(); ++i) {
			CHECK(i % 2 == 0 ? *caches[i] == byName : caches[i]->empty());
			if (i && i % 2 == 0) CHECK(imageCaches.entry(static_cast<ImageFormat>(i - 1)).sortedNamesOnly == true);
		}
		displayConfig::toggleNamesOnly = false;
		sortAfterFilenamesOnlyFlag();
		const std::vector<std::string> byPath{"/a/disk10.iso", "/b/disk1.iso", "/z/disk2.iso"};
		for (std::size_t i = 0; i < caches.size(); ++i) {
			CHECK(i % 2 == 0 ? *caches[i] == byPath : caches[i]->empty());
			if (i && i % 2 == 0) CHECK(imageCaches.entry(static_cast<ImageFormat>(i - 1)).sortedNamesOnly == false);
		}
	}

	/**
	 * @brief Concurrent callers share the limit, including after a worker throws.
	 */
	static void checkSortLimit(std::size_t cap) {
		ScopedOverride<std::size_t> limit(GlobalThreadCaps::SORT_THREAD_CAP, cap);
		bool caught = false;
		try {
			runSortJobs(4, [](std::size_t) { throw std::runtime_error("sort fixture"); });
		} catch (const std::runtime_error&) {
			caught = true;
		}
		CHECK(caught);

		std::atomic<std::size_t> active{0};
		std::atomic<bool> exceeded{false};
		std::latch ready(3);
		auto round = [&] {
			ready.arrive_and_wait();
			std::array<std::atomic<int>, 8> visits{};
			runSortJobs(visits.size(), [&](std::size_t index) {
				if (++active > cap) {
					exceeded = true;
				}
				++visits.at(index);
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
				--active;
			});
			for (const auto& visitsToJob : visits) {
				CHECK(visitsToJob.load() == 1);
			}
		};
		auto first = std::async(std::launch::async, round);
		auto second = std::async(std::launch::async, round);
		round();
		first.get();
		second.get();
		CHECK(!exceeded.load());
	}

	/**
	 * @brief Exercise natural sorting and views.
	 */
	void sortingAndViews() {
		std::vector<std::string> lexical{"disk2", "disk10", "Disk2", "disk2"};
		sortStringsLexically(lexical);
		CHECK(lexical == std::vector<std::string>({"Disk2", "disk10", "disk2", "disk2"}));
		CHECK(naturalCompare("disk2.iso", "disk10.iso") < 0);
		CHECK(naturalCompare("DISK2.ISO", "disk2.iso") < 0); // original-case tie-break
		CHECK(naturalCompare("disk2.iso", "disk2.iso") == 0);
		CHECK(naturalCompare("disk99999999999999999999", "disk100000000000000000000") < 0);
		CHECK(naturalCompare("", "a") < 0);
		// Case and zero tie-breaks apply immediately, before later characters.
		CHECK(naturalCompare("A9", "a1") < 0);
		CHECK(naturalCompare("disk2z", "disk02a") < 0);
		CHECK(naturalCompare("0", "00") < 0);
		CHECK(naturalCompare("000", "1") < 0);
		CHECK(naturalCompare("disk09", "disk10") < 0);
		CHECK(naturalCompare("disk99", "disk100") < 0);
		CHECK(naturalCompare("disk10", "disk11") < 0);
		CHECK(naturalCompare("disk2part9", "disk2part10") < 0);
		CHECK(naturalCompare("disk0002", "disk0002") == 0);
		CHECK(naturalCompare("disk2", "disk2.iso") < 0);
		CHECK(naturalCompare("é2.iso", "é10.iso") < 0);
		CHECK(naturalCompare("disk2a", "disk2A") > 0);
		CHECK(naturalCompare("disk9", "disk1a") > 0);
		CHECK(naturalCompare("disk99999999999999999998", "disk99999999999999999999") < 0);
		std::vector<std::string> files{"/a/disk10.iso", "/z/disk2.iso", "/b/disk1.iso"};
		displayConfig::toggleNamesOnly = false;
		sortFilesCaseInsensitive(files);
		CHECK(files == std::vector<std::string>({"/a/disk10.iso", "/b/disk1.iso", "/z/disk2.iso"}));
		displayConfig::toggleNamesOnly = true;
		sortFilesCaseInsensitive(files);
		CHECK(files == std::vector<std::string>({"/b/disk1.iso", "/z/disk2.iso", "/a/disk10.iso"}));
		// Borrowed filename keys must survive sorting short and long paths alike.
		std::vector<std::string> names{"/a/x2", "x1", "/long/directory/path/x10", "", "/z/x2", "a/"};
		auto original = names;
		sortFilesCaseInsensitive(names);
		auto filename = [](std::string_view path) { return path.substr(path.rfind('/') + 1); };
		CHECK(std::is_sorted(names.begin(), names.end(), [&](const auto& a, const auto& b) {
			return naturalCompare(filename(a), filename(b)) < 0;
		}));
		CHECK(std::is_permutation(names.begin(), names.end(), original.begin(), original.end()));
		displayConfig::toggleNamesOnly = false;
		std::vector<std::string> many;
		for (int n = 4096; n > 0; --n) {
			many.push_back("disk" + std::to_string(n) + ".iso");
		}
		sortFilesCaseInsensitive(many);
		for (int n = 1; n <= 4096; ++n) {
			CHECK(many[n-1] == "disk" + std::to_string(n) + ".iso");
		}
		// Three initial chunks leave a short final run for the second merge.
		many.resize(2003);
		const auto ordered = many;
		std::reverse(many.begin(), many.end());
		sortFilesCaseInsensitive(many);
		CHECK(many == ordered);
		const Indices subset{2, 0};
		StringListView view(files, subset);
		CHECK(view.size() == 2 && !view.empty());
		CHECK(&view[0] == &files[2] && &view[1] == &files[0]);
		const Indices empty;
		CHECK(StringListView(files, empty).empty());
		const StringListView fullView(files);
		CHECK(fullView.size() == files.size() && !fullView.empty());
		for (std::size_t i = 0; i < fullView.size(); ++i) {
			CHECK(&fullView[i] == &files[i]);
		}
		const std::vector<std::string> emptyFiles;
		CHECK(StringListView(emptyFiles).empty());
		checkSharedDirectories();
		checkConversionFormats();
		checkImageCacheMapping();
		checkSortLimit(1);
		checkSortLimit(2);
		checkCacheSorting();
	}
} // namespace isocmd_tests
