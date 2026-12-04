// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.core.imageCacheStore;

import std;

export extern "C++" {
struct ImageCacheEntry { std::vector<std::string> files; std::mutex mutex; };
class ImageCacheStore {
public:
 enum class Kind { binImg, mdfMds, nrg, daaGbi, uif, b5i, cdi, pdi };
 /// Direct access is for the UI thread after workers have joined, or under the entry mutex.
 ImageCacheEntry& entry(Kind kind) { return entries_[static_cast<std::size_t>(kind)]; }
 /// Copies the cached paths while holding the owning entry mutex.
 std::unordered_set<std::string> lookupSnapshot(Kind kind);
 /// Removes all occurrences of a path under the owning entry mutex.
 void erasePath(Kind kind, const std::string& path);
 static std::optional<Kind> kindFor(std::string_view mode) {
  if (mode == "bin") return Kind::binImg;
  if (mode == "mdf") return Kind::mdfMds;
  if (mode == "nrg") return Kind::nrg;
  if (mode == "daa") return Kind::daaGbi;
  if (mode == "uif") return Kind::uif;
  if (mode == "b5i") return Kind::b5i;
  if (mode == "cdi") return Kind::cdi;
  if (mode == "pdi") return Kind::pdi;
  return std::nullopt;
 }
private:
 std::array<ImageCacheEntry, 8> entries_;
};
inline ImageCacheStore imageCaches;

} // extern "C++"
