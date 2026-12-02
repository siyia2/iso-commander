// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.core.lists;

import std;
import isocmd.core.imageCacheStore;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

namespace GlobalState {

	// Global vector state
	extern std::vector<std::string> globalIsoFileList;
	inline auto& binImgFilesCache = imageCaches.entry(ImageCacheStore::Kind::binImg).files;
	inline auto& mdfMdsFilesCache = imageCaches.entry(ImageCacheStore::Kind::mdfMds).files;
	inline auto& nrgFilesCache = imageCaches.entry(ImageCacheStore::Kind::nrg).files;
	inline auto& daaGbiFilesCache = imageCaches.entry(ImageCacheStore::Kind::daaGbi).files;
	inline auto& uifFilesCache = imageCaches.entry(ImageCacheStore::Kind::uif).files;
	inline auto& b5iFilesCache = imageCaches.entry(ImageCacheStore::Kind::b5i).files;
	inline auto& cdiFilesCache = imageCaches.entry(ImageCacheStore::Kind::cdi).files;
	inline auto& pdiFilesCache = imageCaches.entry(ImageCacheStore::Kind::pdi).files;

} // namespace GlobalState

} // extern "C++"
