// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file
 * @brief Checks natural ordering, sort modes and list views.
 */

#include "../common/testHarness.h"

import isocmd.core.lists;
import isocmd.ui.display.display;
import isocmd.ui.display.stringListView;
import isocmd.util.sort;

namespace isocmd_tests {

	/** @brief Empty caches remain empty while populated caches are re-sorted. */
	static void checkCacheSorting() {
		const std::array caches{
			&GlobalState::globalIsoFileList, &GlobalState::binImgFilesCache,
			&GlobalState::mdfMdsFilesCache, &GlobalState::nrgFilesCache,
			&GlobalState::daaGbiFilesCache, &GlobalState::uifFilesCache,
			&GlobalState::b5iFilesCache, &GlobalState::cdiFilesCache,
			&GlobalState::pdiFilesCache
		};
		struct RestoreCaches {
			decltype(caches)& targets;
			std::array<std::vector<std::string>, 9> saved;
			bool namesOnly = displayConfig::toggleNamesOnly;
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
		checkCacheSorting();

	}

} // namespace isocmd_tests
