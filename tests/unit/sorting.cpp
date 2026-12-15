// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file sorting.cpp
 * @brief Checks natural ordering, sort modes and list views.
 */

#include "../common/testHarness.h"

import isocmd.core.imageCacheStore;
import isocmd.converters.shared.imageFormat;
import isocmd.core.isoList;
import isocmd.ui.display.display;
import isocmd.ui.display.stringListView;
import isocmd.util.sort;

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
		CHECK(conversionFormat("ccd") == ImageFormat::Ccd);
		CHECK(conversionFormat("img") == ImageFormat::Ccd);
		CHECK(conversionFormat("bwi") == ImageFormat::B5i);
		CHECK(conversionFormat("gbi") == ImageFormat::Daa);
		for (auto key : {"ccd", "img", "bwi", "gbi"})
			CHECK(!imageInfoForKey(key));
		for (auto key : {"", ".img", "iso", "unknown"})
			CHECK(!conversionFormat(key));
	}

	/**
	 * @brief Supported modes resolve to distinct entries; unknown modes do not resolve.
	 */
	static void checkImageCacheMapping() {
		using Kind = ImageCacheStore::Kind;
		const std::array<std::pair<std::string_view, Kind>, 8> mappings{{
			{"bin", Kind::binImg}, {"mdf", Kind::mdfMds}, {"nrg", Kind::nrg},
			{"daa", Kind::daaGbi}, {"uif", Kind::uif}, {"b5i", Kind::b5i},
			{"cdi", Kind::cdi}, {"pdi", Kind::pdi}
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
		for (const std::string_view mode : {"", "img", "gbi", "bwi", "iso", "unknown"})
			CHECK(!ImageCacheStore::kindFor(mode));
	}

	/**
	 * @brief Empty caches remain empty while populated caches are re-sorted.
	 */
	static void checkCacheSorting() {
		const std::array caches{
			&GlobalState::globalIsoFileList, &imageCaches.entry(ImageCacheStore::Kind::binImg).files,
			&imageCaches.entry(ImageCacheStore::Kind::mdfMds).files, &imageCaches.entry(ImageCacheStore::Kind::nrg).files,
			&imageCaches.entry(ImageCacheStore::Kind::daaGbi).files, &imageCaches.entry(ImageCacheStore::Kind::uif).files,
			&imageCaches.entry(ImageCacheStore::Kind::b5i).files, &imageCaches.entry(ImageCacheStore::Kind::cdi).files,
			&imageCaches.entry(ImageCacheStore::Kind::pdi).files
		};
		struct RestoreCaches {
			decltype(caches)& targets;
			std::array<std::vector<std::string>, 9> saved;
			bool namesOnly = displayConfig::toggleNamesOnly;

			/**
			 * @brief Restore the global file lists after cache sorting tests.
			 */
			~RestoreCaches() {
				for (std::size_t i = 0; i < targets.size(); ++i) targets[i]->swap(saved[i]);
				displayConfig::toggleNamesOnly = namesOnly;
			}
		} restore{caches, {}};
		for (std::size_t i = 0; i < caches.size(); ++i) caches[i]->swap(restore.saved[i]);
		sortAfterFilenamesOnlyFlag();
		for (auto* cache : caches) CHECK(cache->empty());
		const std::vector<std::string> unsorted{"/a/disk10.iso", "/z/disk2.iso", "/b/disk1.iso"};
		for (std::size_t i = 0; i < caches.size(); i += 2) *caches[i] = unsorted;
		displayConfig::toggleNamesOnly = true;
		sortAfterFilenamesOnlyFlag();
		const std::vector<std::string> byName{"/b/disk1.iso", "/z/disk2.iso", "/a/disk10.iso"};
		for (std::size_t i = 0; i < caches.size(); ++i)
			CHECK(i % 2 == 0 ? *caches[i] == byName : caches[i]->empty());
		displayConfig::toggleNamesOnly = false;
		sortAfterFilenamesOnlyFlag();
		const std::vector<std::string> byPath{"/a/disk10.iso", "/b/disk1.iso", "/z/disk2.iso"};
		for (std::size_t i = 0; i < caches.size(); ++i)
			CHECK(i % 2 == 0 ? *caches[i] == byPath : caches[i]->empty());
	}

	/**
	 * @brief Exercise natural sorting and views.
	 */
	void sortingAndViews() {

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
		displayConfig::toggleNamesOnly = false;
		std::vector<std::string> many;
		for (int n = 4096; n > 0; --n) many.push_back("disk" + std::to_string(n) + ".iso");
		sortFilesCaseInsensitive(many);
		for (int n = 1; n <= 4096; ++n) CHECK(many[n-1] == "disk" + std::to_string(n) + ".iso");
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
		for (std::size_t i = 0; i < fullView.size(); ++i) CHECK(&fullView[i] == &files[i]);
		const std::vector<std::string> emptyFiles;
		CHECK(StringListView(emptyFiles).empty());
		checkConversionFormats();
		checkImageCacheMapping();
		checkCacheSorting();

	}

} // namespace isocmd_tests
