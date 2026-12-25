// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file records.cppm
 * @brief Structured mount and unmount outcomes and mount-point parsing.
 */

export module isocmd.backend.ops.mounts.records;

import std;

export {
	/** @brief Derive the deterministic mount point for an image path. */
	std::string buildMountPoint(const std::string& isoFile);

	/** @brief Parse a mount point into directory prefix, filename and hash suffix. */
	std::tuple<std::string_view, std::string_view, std::string_view> parseMountPointComponents(std::string_view dir);


	/**
	 * @brief Outcome category of one mount result.
	 */
	enum class MountRecKind : std::uint8_t { Completed, Skipped, Failed, ContextFailed };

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
	 * (interned), and unused for Skipped records. ContextFailed is a batch-level
	 * failure with no image path or code.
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
				if (x != y) {
					return x < y ? -1 : 1;
				}
			}
			if (a.size() == b.size()) {
				return 0;
			}
			return a.size() < b.size() ? -1 : 1;
		}

		/**
		 * @brief Sort compact references, materializing full lines only for ties and output.
		 */
		template <class Record, class Select, class Key, class Format>
		void emitSorted(const std::vector<Record>& records, Select select, Key key, Format format,
			const std::function<void(std::string_view)>& emit) {
			// Sort by a derived key while borrowing the original record.
			struct Ref {
				std::string key;
				const Record* record;
			};

			std::vector<Ref> refs;
			for (const auto& r : records) {
				if (select(r)) {
					refs.push_back({key(r), &r});
				}
			}

			std::sort(refs.begin(), refs.end(), [&](const Ref& a, const Ref& b) {
				if (int c = compareIgnoreCase(a.key, b.key)) {
					return c < 0;
				}
				if (a.record == b.record) {
					return false;
				}
				const auto left = format(*a.record);
				const auto right = format(*b.record);
				if (int c = compareIgnoreCase(left, right)) {
					return c < 0;
				}
				return left < right;
			});
			std::optional<std::string> previous;
			for (const auto& ref : refs) {
				auto line = format(*ref.record);
				if (previous && line == *previous) {
					continue;
				}
				emit(line);
				previous = std::move(line);
			}
		}
	} // namespace mount_records
}
