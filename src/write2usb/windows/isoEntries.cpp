// SPDX-License-Identifier: GPL-3.0-or-later

/** @file isoEntries.cpp
 *  @brief Collect Windows ISO paths without throwing filesystem allocations.
 */
module;

#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>

module isocmd.write2usb.windows.windowsWriterEngine;

import std;
import isocmd.platform.posix;

namespace write2usb_detail {
	namespace {
		bool sameName(std::string_view name, std::string_view lower) {
			return std::ranges::equal(name, lower, {}, [](unsigned char ch) { return std::tolower(ch); });
		}

		bool onEsp(std::string_view relative, IsoType type) {
			if (type == IsoType::FatOnly) return true;
			const auto top = relative.substr(0, relative.find('/'));
			return sameName(top, "efi") || sameName(top, "boot") || sameName(relative, "sources/boot.wim");
		}

		struct IsoWalk {
			std::size_t rootLength;
			IsoType type;
			std::string_view fat, ntfs;
			IsoEntryList& payload;
			IsoEntryList& esp;
			std::uint64_t& total;
			bool (*cancelled)();
			char path[PATH_MAX];

			bool visit(std::size_t length) {
				posix::Stat info{};
				if (posix::lstat(path, &info) != 0) return false;
				if (S_ISLNK(info.st_mode)) return true;

				const std::string_view source(path, length);
				const auto suffix = source.substr(rootLength);
				const bool boot = onEsp(suffix.substr(1), type);
				const bool directory = posix::isDirectory(info.st_mode);
				const std::uint64_t size = posix::isRegular(info.st_mode) ? info.st_size : 0;
				auto& list = boot ? esp : payload;
				if (!list.append({source, boot ? fat : ntfs, suffix, size, directory})) return false;
				total += size;
				return !directory || scan(length);
			}

			bool scan(std::size_t length) {
				DIR* dir = ::opendir(path);
				if (!dir) return false;
				const bool ok = readChildren(dir, length);
				return ::closedir(dir) == 0 && ok;
			}

			bool readChildren(DIR* dir, std::size_t length) {
				while (!cancelled()) {
					posix::error() = 0;
					const auto* entry = ::readdir(dir);
					if (!entry) return posix::error() == 0;
					const std::string_view name(entry->d_name);
					if (name == "." || name == "..") continue;
					if (length + 1 + name.size() >= sizeof path) return false;
					path[length] = '/';
					name.copy(path + length + 1, name.size());
					const auto end = length + 1 + name.size();
					path[end] = 0;
					if (!visit(end)) return false;
				}
				return false;
			}
		};
	}

	bool enumerateIsoEntries(std::string_view root, IsoType type, std::string_view fat,
		std::string_view ntfs, IsoEntryList& payload, IsoEntryList& esp,
		std::uint64_t& total, bool (*cancelled)()) {
		if (root.empty() || root.size() >= PATH_MAX) return false;
		IsoWalk walk{root.size(), type, fat, ntfs, payload, esp, total, cancelled, {}};
		root.copy(walk.path, root.size());
		return walk.scan(root.size()) && total != 0;
	}
}
