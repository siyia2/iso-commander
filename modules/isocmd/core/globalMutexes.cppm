// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.core.globalMutexes;

import std;
import isocmd.core.imageCacheStore;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

//=======================================
//          GLOBAL  MUTEXES
//=======================================
namespace GlobalMutexes {

	// Protects verbose result sets.
	inline std::mutex globalSetsMutex;

	// Protects file counts in searchImage.cpp and searchIso.cpp.
	inline std::mutex couNtMutex;

	// --- Global State Mutexes ---
	inline std::mutex updateListMutex;
	inline auto& binImgCacheMutex = imageCaches.entry(ImageCacheStore::Kind::binImg).mutex;
	inline auto& mdfMdsCacheMutex = imageCaches.entry(ImageCacheStore::Kind::mdfMds).mutex;
	inline auto& nrgCacheMutex = imageCaches.entry(ImageCacheStore::Kind::nrg).mutex;
	inline auto& daaGbiCacheMutex = imageCaches.entry(ImageCacheStore::Kind::daaGbi).mutex;
	inline auto& uifCacheMutex = imageCaches.entry(ImageCacheStore::Kind::uif).mutex;
	inline auto& b5iCacheMutex = imageCaches.entry(ImageCacheStore::Kind::b5i).mutex;
	inline auto& cdiCacheMutex = imageCaches.entry(ImageCacheStore::Kind::cdi).mutex;
	inline auto& pdiCacheMutex = imageCaches.entry(ImageCacheStore::Kind::pdi).mutex;
}

} // extern "C++"
