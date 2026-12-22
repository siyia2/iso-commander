// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mountRecords.cppm
 * @brief Structured records for mount and unmount outcomes.
 */

export module isocmd.ops.mountRecords;

import std;

export {

	/**
	 * @brief Outcome category of one mount result.
	 */
	enum class MountRecKind : std::uint8_t { Completed, Skipped, Failed };

	/**
	 * @brief Compact result of one mount attempt.
	 *
	 * Mount results used to be stored as fully formatted, colour-coded lines (about
	 * 300 bytes each). A record keeps only what is needed to rebuild the line:
	 * the image path and a code. The mount point is derived from the path, so it is
	 * not stored. The line is formatted only when it is printed
	 * (see forEachMountLine()).
	 *
	 * @c code is a pointer to a string with static storage duration: the failure
	 * reason for Failed records, the filesystem type for Completed records
	 * (interned), and unused for Skipped records.
	 */
	struct MountRecord {
		std::string  isoPath;
		const char*  code = nullptr;
		MountRecKind kind = MountRecKind::Completed;
	};

	/**
	 * @brief Compact result of one unmount attempt (same idea as MountRecord).
	 *
	 * @c messageKey is one of the string literals "success", "error", "cancel",
	 * "root_error"; the line is built from it and @c mountPoint when printed.
	 */
	struct UmountRecord {
		std::string mountPoint;
		const char* messageKey = nullptr;
		bool        completed  = false;
	};

	namespace mount_records {
		/**
		 * @brief Case-insensitive three-way compare, the same ordering verbosePrint() uses.
		 */
		inline int compareIgnoreCase(std::string_view a, std::string_view b) {

			const std::size_t n = std::min(a.size(), b.size());
			for (std::size_t i = 0; i < n; ++i) {
				const int x = std::tolower(static_cast<unsigned char>(a[i]));
				const int y = std::tolower(static_cast<unsigned char>(b[i]));
				if (x != y) return x < y ? -1 : 1;
			}
			if (a.size() == b.size()) return 0;
			return a.size() < b.size() ? -1 : 1;
		}

		struct RecordRef {
			std::string key;
			const void* record;
		};

		/**
		 * @brief Shared ordering and emission for mount and unmount records.
		 */
		inline void emitSortedRefs(std::vector<RecordRef>& refs,
			const std::function<std::string(const void*)>& format,
			const std::function<void(std::string_view)>& emit) {
			std::sort(refs.begin(), refs.end(), [&](const RecordRef& a, const RecordRef& b) {
				if (int c = compareIgnoreCase(a.key, b.key)) return c < 0;
				if (a.record == b.record) return false;
				const auto left = format(a.record);
				const auto right = format(b.record);
				if (int c = compareIgnoreCase(left, right)) return c < 0;
				return left < right;
			});
			std::optional<std::string> previous;
			for (const auto& ref : refs) {
				auto line = format(ref.record);
				if (previous && line == *previous) continue;
				emit(line);
				previous = std::move(line);
			}
		}

		/**
		 * @brief Collect typed records before shared sorting and formatting.
		 */
		template <class Record, class Select, class Key, class Format>
		void emitSorted(const std::vector<Record>& records, Select select, Key key, Format format,
			const std::function<void(std::string_view)>& emit) {
			std::vector<RecordRef> refs;
			for (const auto& r : records)
				if (select(r))
					refs.push_back({key(r), &r});
			emitSortedRefs(refs, [&](const void* record) {
				return format(*static_cast<const Record*>(record));
			}, emit);
		}
	}
}
