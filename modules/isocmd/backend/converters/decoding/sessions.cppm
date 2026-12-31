// SPDX-License-Identifier: GPL-3.0-or-later

/** @file sessions.cppm
 * @brief Restore absolute ISO 9660 block addresses across data sessions.
 */
export module isocmd.backend.converters.decoding.sessions;

import std;
import isocmd.backend.platform.posix;
import isocmd.backend.infra.cancellation;
import isocmd.backend.converters.decoding.legacySector;

export namespace isocmd_sessions {
	/** @brief One physical data track and the disc address of its first payload. */
	struct Track {
		isocmd_legacy_sector::LegacySectorLayout layout;
		std::uint64_t lba;
	};

	/** @brief Ordered CD data tracks with pregaps omitted. */
	class Image {
		using Block = std::array<unsigned char, 2048>;
		std::vector<Track> tracks;
		std::uint64_t physicalEnd = 0, logicalEnd = 0;
		unsigned entries = 0;
		std::vector<Block> descriptors;
		std::atomic<bool>* validationCancelled = nullptr;

		/** @brief Read one logical block without crossing a track boundary. */
		static bool readBlock(std::istream& in, const Track& track, std::uint64_t index, Block& block) {
			const auto& layout = track.layout;
			if (index >= layout.count) {
				return false;
			}
			const auto pos = layout.base + (layout.skip + index) * layout.stride + layout.offset;
			return in.seekg(static_cast<std::streamoff>(pos)) &&
				in.read(reinterpret_cast<char*>(block.data()), block.size());
		}

		/** @brief Logical view through the last contiguous track of the current session. */
		struct Volume {
			std::span<const Track> tracks;
			std::uint64_t lba, count;

			const Track* locate(std::uint64_t index) const {
				const auto it = std::ranges::upper_bound(tracks, index, {}, &Track::lba);
				return it == tracks.begin() ? nullptr : &*std::prev(it);
			}

			bool read(std::istream& in, std::uint64_t index, Block& block) const {
				const auto* track = locate(index);
				return track && readBlock(in, *track, index - track->lba, block);
			}
		};

		/** @brief Check the self-entry at the first block of each directory. */
		static bool matchesSelf(const Block& directory, std::uint32_t extent, std::uint32_t length) {
			return length % 2048 == 0 && directory[0] >= 34 && (directory[25] & 2) && directory[32] == 1 && directory[33] == 0 &&
				isocmd_legacy_sector::legacyBothEndian(directory.data() + 2, 4) == extent &&
				isocmd_legacy_sector::legacyBothEndian(directory.data() + 10, 4) == length;
		}

		/** @brief A recorded size can be either an absolute end or a session length. */
		struct SessionBounds {
			std::uint64_t earliest = 0;
			std::uint64_t latest = 0;
			bool flat = false;
			bool exact = false;
			std::uint64_t catalogEnd = 0;
			// Number of sectors available from LBA 16 before the first referenced block.
			std::uint64_t writable = std::numeric_limits<std::uint64_t>::max();
		};

		/** @brief Validate reachable file and directory ranges against recorded data tracks. */
		struct DirectoryScan {
			const Volume& volume;
			SessionBounds& bounds;
			std::uint64_t limit;
			std::vector<bool> queued;
			std::vector<std::uint64_t> pending;
			struct Directory {
				std::uint32_t extent, length;
				std::uint64_t parent;
				std::string name;
			};
			std::unordered_map<std::uint64_t, Directory> directories;
			std::atomic<bool>* cancelled;

			bool covered(std::uint64_t first, std::uint64_t end) {
				if (end > 16) {
					bounds.writable = std::min(bounds.writable, std::max<std::uint64_t>(first, 16) - 16);
				}
				while (first < end) {
					const auto* track = volume.locate(first);
					if (!track || first >= track->lba + track->layout.count) {
						return false;
					}
					first = track->lba + track->layout.count;
				}
				return true;
			}

			/** @brief Decode one integer in the path table's byte order. */
			static unsigned number(const unsigned char* data, unsigned width, bool little) {
				unsigned value = 0;
				for (unsigned i = 0; i < width; ++i) {
					value = (value << 8) | data[little ? width - 1 - i : i];
				}
				return value;
			}

			/** @brief The root names itself. Other parents precede their children. */
			bool validParent(std::span<const std::uint64_t> order, unsigned parent,
				std::uint64_t first, std::uint64_t root) const {
				if (order.empty()) {
					return first == root && parent == 1;
				}
				return parent && parent <= order.size() && order[parent - 1] == directories.at(first).parent;
			}

			/** @brief Match every path to a reachable directory and its preceding parent. */
			bool validTable(std::vector<unsigned char>& bytes, bool little, std::uint64_t root) const {
				std::vector<std::uint64_t> order;
				std::unordered_set<std::uint64_t> seen;
				for (std::size_t i = 0; i < bytes.size();) {
					auto* row = bytes.data() + i;
					const unsigned size = 8 + row[0] + (row[0] & 1);
					if (GlobalState::observeCancellation(cancelled) || !row[0] || size > bytes.size() - i ||
						((row[0] & 1) && row[size - 1])) {
						return false;
					}
					const auto extent = number(row + 2, 4, little);
					const auto parent = number(row + 6, 2, little);
					const auto first = std::uint64_t(extent) + row[1];
					const auto it = directories.find(first);
					if (it == directories.end() || it->second.extent != extent || !seen.insert(first).second ||
						it->second.name != std::string_view(reinterpret_cast<const char*>(row + 8), row[0])) {
						return false;
					}
					if (!validParent(order, parent, first, root)) {
						return false;
					}
					order.push_back(first);
					if (!little) {
						std::reverse(row + 2, row + 6);
						std::reverse(row + 6, row + 8);
					}
					i += size;
				}
				return seen.size() == directories.size();
			}

			/** @brief Read complete records even when an identifier crosses a sector boundary. */
			bool readTable(std::istream& in, std::uint64_t first, std::vector<unsigned char>& bytes) const {
				Block block;
				for (std::size_t i = 0; i < bytes.size(); i += block.size()) {
					if (GlobalState::observeCancellation(cancelled) || !volume.read(in, first++, block)) {
						return false;
					}
					std::copy_n(block.begin(), std::min(block.size(), bytes.size() - i), bytes.begin() + i);
				}
				return true;
			}

			/** @brief Validate and compare mandatory and optional Type L and Type M copies. */
			bool pathTables(std::istream& in, const Block& descriptor) {
				const auto bytes = isocmd_legacy_sector::legacyBothEndian(descriptor.data() + 132, 4);
				if (!bytes || *bytes < 10 || *bytes > directories.size() * 264) {
					return false;
				}
				const auto blocks = (std::uint64_t(*bytes) + 2047) / 2048;
				const auto root = number(descriptor.data() + 158, 4, true);
				std::vector<unsigned char> original;
				for (unsigned offset : {140u, 144u, 148u, 152u}) {
					const auto first = number(descriptor.data() + offset, 4, offset < 148);
					if (!first && (offset == 144 || offset == 152)) {
						continue;
					}
					const auto end = first + blocks;
					if (!first || end > queued.size() || !covered(first, end)) {
						return false;
					}
					std::vector<unsigned char> table(*bytes);
					if (!readTable(in, first, table) || !validTable(table, offset < 148, root) ||
						(!original.empty() && original != table)) {
						return false;
					}
					original = std::move(table);
					limit = std::max(limit, end);
				}
				return true;
			}

			/** @brief Queue whole directories so file sections stay in recording order. */
			bool queueDirectory(std::uint64_t first, std::uint64_t end, Directory dir) {
				for (auto i = first; i < end; ++i) {
					if (queued[i]) {
						return false;
					}
					queued[i] = true;
				}
				directories.emplace(first, std::move(dir));
				pending.push_back(first);
				return true;
			}

			/** @brief Include any extended attribute blocks even when the file itself is empty. */
			bool includeRange(std::uint64_t extent, std::uint64_t end) {
				if (end > queued.size() || !covered(extent, end)) {
					return false;
				}
				limit = std::max(limit, end);
				return true;
			}

			bool record(const unsigned char* entry, std::uint64_t parent) {
				using isocmd_legacy_sector::legacyBothEndian;
				const auto extent = legacyBothEndian(entry + 2, 4);
				const auto length = legacyBothEndian(entry + 10, 4);
				if (!extent || !length || legacyBothEndian(entry + 28, 2) != 1 || (entry[25] & 130) == 130) {
					return false;
				}
				const auto first = std::uint64_t(*extent) + entry[1];
				if (!*length) {
					return !(entry[25] & 2) && (!entry[1] || includeRange(*extent, first));
				}
				const auto blocks = (std::uint64_t(*length) + 2047) / 2048;
				const auto unit = entry[26], gap = entry[27];
				if ((!unit && gap) || (unit && (entry[25] & 2))) {
					return false;
				}
				// Only gaps between file units occupy space, never a trailing gap.
				const auto end = first + blocks + (unit ? (blocks - 1) / unit * gap : 0);
				if (!includeRange(*extent, end)) {
					return false;
				}
				return !(entry[25] & 2) || queueDirectory(first, end, {*extent, *length, parent,
					std::string(reinterpret_cast<const char*>(entry + 33), entry[32])});
			}

			/** @brief Require a complete self and parent pair at the directory start. */
			bool header(const Block& block, std::uint64_t first, const Directory& dir) const {
				const auto& parent = directories.at(dir.parent);
				const auto* up = block.data() + block[0];
				using isocmd_legacy_sector::legacyBothEndian;
				return matchesSelf(block, dir.extent, dir.length) && block[1] == first - dir.extent &&
					up[0] >= 34 && (up[25] & 2) && up[32] == 1 && up[33] == 1 &&
					up[1] == dir.parent - parent.extent && legacyBothEndian(up + 2, 4) == parent.extent &&
					legacyBothEndian(up + 10, 4) == parent.length;
			}

			/** @brief Carry an unfinished file identifier across sector padding. */
			struct Continuation {
				std::string name;
				unsigned flags = 0;
			};

			/** @brief Match file identity and require whole blocks before the final section. */
			bool section(const unsigned char* entry, Continuation& next) const {
				const std::string_view name(reinterpret_cast<const char*>(entry + 33), entry[32]);
				const unsigned flags = entry[25] & 0x7f;
				if (!next.name.empty() && (next.name != name || next.flags != flags)) {
					return false;
				}
				if (entry[25] & 128) {
					const auto length = isocmd_legacy_sector::legacyBothEndian(entry + 10, 4);
					if ((flags & 2) || !length || !*length || *length % 2048) {
						return false;
					}
					next.name = name;
					next.flags = flags;
				} else {
					next.name.clear();
				}
				return true;
			}

			/** @brief Check record bounds before reading the identifier and its optional pad byte. */
			static bool validRecord(const unsigned char* entry, std::size_t remaining) {
				if (entry[0] < 34 || (entry[0] & 1) || entry[0] > remaining || (entry[25] & 0x60)) {
					return false;
				}
				const unsigned length = entry[32];
				return length && 33 + (length | 1u) <= entry[0] && ((length & 1) || !entry[33 + length]);
			}

			bool inspect(const Block& block, std::uint64_t first, bool initial, Continuation& next) {
				std::size_t i = 0;
				for (; i < block.size() && block[i]; i += block[i]) {
					const auto* entry = block.data() + i;
					if (!validRecord(entry, block.size() - i) || !section(entry, next)) {
						return false;
					}
					if (initial && (!i || i == block[0])) {
						if (isocmd_legacy_sector::legacyBothEndian(entry + 28, 2) != 1 || entry[26] || entry[27]) {
							return false;
						}
					} else if ((entry[32] == 1 && entry[33] <= 1) || !record(entry, first)) {
						return false;
					}
				}
				// A zero record length begins padding through the end of this sector.
				return std::all_of(block.begin() + i, block.end(), [](unsigned char byte) { return !byte; });
			}

			bool resolve(std::istream& in, const Block& descriptor) {
				if (!record(descriptor.data() + 156, number(descriptor.data() + 158, 4, true))) {
					return false;
				}
				while (!pending.empty()) {
					const auto first = pending.back();
					pending.pop_back();
					const auto& dir = directories.at(first);
					Continuation next;
					for (std::uint64_t offset = 0; offset < dir.length; offset += 2048) {
						Block block;
						if (GlobalState::observeCancellation(cancelled) || !volume.read(in, first + offset / 2048, block) ||
							(!offset && !header(block, first, dir)) || !inspect(block, first, !offset, next)) {
							return false;
						}
					}
					if (!next.name.empty()) {
						return false;
					}
				}
				return pathTables(in, descriptor);
			}
		};

		/** @brief Collect plausible ends before normalizing the complete descriptor set. */
		static bool normalizeSize(std::istream& in, const Volume& volume, const Block& block, std::uint64_t size,
			std::uint64_t rootEnd, SessionBounds& ends, std::atomic<bool>* cancelled) {
			const auto latest = size <= volume.count ? volume.lba + size : size;
			auto earliest = size >= rootEnd ? size : latest;
			if (latest > volume.lba + volume.count || rootEnd > latest) {
				return false;
			}
			if (!ends.flat || volume.lba) {
				DirectoryScan scan{volume, ends, rootEnd, std::vector<bool>(latest), {}, {}, cancelled};
				if (!scan.resolve(in, block)) {
					return false;
				}
				if (scan.limit > earliest) {
					earliest = latest;
				}
			}
			if (ends.latest && ends.latest != latest) {
				return false;
			}
			ends.earliest = std::max(ends.earliest, earliest);
			ends.latest = latest;
			ends.exact |= size == volume.count;
			return true;
		}

		/** @brief Use evidence from every directory tree before rewriting any size. */
		static void applySize(std::vector<Block>& set, const SessionBounds& ends) {
			const auto limit = ends.exact ? ends.latest : ends.earliest;
			for (auto& block : set) {
				if (block[0] == 1 || block[0] == 2) {
					for (unsigned i = 0; i < 4; ++i) {
						block[80 + i] = block[87 - i] = static_cast<unsigned char>(limit >> (8 * i));
					}
				}
			}
		}

		/** @brief Require a fixed-length root directory record with the single zero identifier. */
		static bool validRootRecord(const unsigned char* record) {
			return record[0] == 34 && !(record[25] & 0x60) && !record[1] && (record[25] & 2) && record[32] == 1 && !record[33];
		}

		/** @brief Bound the recorded volume and translate session-relative sizes. */
		static bool checkRoot(std::istream& in, const Volume& volume, const Block& block, SessionBounds& ends,
			std::atomic<bool>* cancelled) {
			using isocmd_legacy_sector::legacyBothEndian;
			const auto size = legacyBothEndian(block.data() + 80, 4);
			const auto root = legacyBothEndian(block.data() + 158, 4);
			const auto length = legacyBothEndian(block.data() + 166, 4);
			const auto end = volume.lba + volume.count;
			if (block[881] != 1 || !size || !root || !length || !*length || *size > end ||
				legacyBothEndian(block.data() + 128, 2) != 2048 || legacyBothEndian(block.data() + 120, 2) != 1 ||
				legacyBothEndian(block.data() + 124, 2) != 1 || !validRootRecord(block.data() + 156)) {
				return false;
			}
			const auto rootEnd = *root + (std::uint64_t(*length) + 2047) / 2048;
			Block directory;
			if (*root < volume.lba + 18 || rootEnd > end ||
				!volume.read(in, *root, directory) || !matchesSelf(directory, *root, *length)) {
				return false;
			}
			return normalizeSize(in, volume, block, *size, rootEnd, ends, cancelled);
		}

		/** @brief Check the El Torito catalog location and its validation entry. */
		static bool checkBoot(std::istream& in, const Volume& volume, const Block& block, SessionBounds& ends) {
			if (std::memcmp(block.data() + 7, "EL TORITO SPECIFICATION", 23)) {
				return true;
			}
			const auto catalog = DirectoryScan::number(block.data() + 71, 4, true);
			Block data;
			if (!catalog || !volume.read(in, catalog, data) || data[0] != 1 || data[30] != 0x55 || data[31] != 0xaa) {
				return false;
			}
			unsigned sum = 0;
			for (unsigned i = 0; i < 32; i += 2) {
				sum += DirectoryScan::number(data.data() + i, 2, true);
			}
			if (catalog >= 16) {
				ends.writable = std::min<std::uint64_t>(ends.writable, catalog - 16);
			}
			ends.catalogEnd = std::max(ends.catalogEnd, std::uint64_t(catalog) + 1);
			return !(sum & 0xffff);
		}

		/** @brief Grow the descriptor set only into zero padding within the first volume. */
		static bool fitsSet(std::istream& in, const Track& first, std::size_t capacity,
			std::size_t needed, const SessionBounds& bounds) {
			if (needed > bounds.writable) {
				return false;
			}
			for (auto i = capacity; i < needed; ++i) {
				Block block;
				if (!readBlock(in, first, 16 + i, block) || block != Block{}) {
					return false;
				}
			}
			return true;
		}

		/** @brief Read a complete descriptor set, including any supplementary volumes. */
		static bool readSet(std::istream& in, const Volume& volume, std::vector<Block>& set,
			std::atomic<bool>* cancelled, SessionBounds* result = nullptr) {
			SessionBounds local;
			auto& ends = result ? *result : local;
			bool primary = false;
			for (unsigned i = 16; i < 64; ++i) {
				auto& block = set.emplace_back();
				if (!volume.read(in, volume.lba + i, block) || std::memcmp(block.data() + 1, "CD001\x01", 6)) {
					return false;
				}
				if (block[0] == 255) {
					if (ends.catalogEnd > ends.latest) {
						return false;
					}
					if (ends.catalogEnd > ends.earliest) {
						ends.earliest = ends.latest;
					}
					applySize(set, ends);
					return primary;
				}
				if (block[0] == 0) {
					if (!checkBoot(in, volume, block, ends)) {
						return false;
					}
					continue;
				}
				if ((block[0] != 1 && block[0] != 2) || !checkRoot(in, volume, block, ends, cancelled)) {
					return false;
				}
				primary |= block[0] == 1;
			}
			return false;
		}

		/** @brief Replace the initial descriptor set without counting its sectors twice. */
		static bool writeSet(std::ostream& out, const std::vector<Block>& set, std::atomic<bool>* cancelled) {
			out.seekp(16 * 2048);
			for (const auto& block : set) {
				if (GlobalState::observeCancellation(cancelled) ||
					!out.write(reinterpret_cast<const char*>(block.data()), block.size())) {
					return false;
				}
			}
			return out.good();
		}

		/** @brief Keep adjacent descriptors together even when validation fails before the terminator. */
		static bool startsSet(const Block& probe, std::uint64_t lba, std::uint64_t& continuation) {
			if (std::memcmp(probe.data() + 1, "CD001", 5)) {
				return false;
			}
			const bool first = lba != continuation;
			// A stray signature cannot begin a set. Keep a recognizable primary with a
			// damaged version grouped with its suffix so it cannot be retried one block late.
			const bool start = probe[0] <= 1 && probe[6] == 1;
			if (first && !start && !(probe[0] == 1 && validRootRecord(probe.data() + 156))) {
				return false;
			}
			continuation = probe[0] == 255 ? 0 : lba + 1;
			return first && start;
		}

		/** @brief Search a bounded window for each plausible end, skipping any space between windows. */
		static bool scanFlat(std::istream& in, const Track& first, SessionBounds ends,
			std::size_t capacity, std::vector<Block>& latest, std::atomic<bool>* cancelled) {
			constexpr std::uint64_t window = 16384;
			const auto count = first.layout.count;
			std::vector<Track> previous{first};
			previous.back().layout.count = ends.latest;
			auto start = ends.earliest;
			std::uint64_t continuation = 0;
			while (start + 18 < count && start < ends.latest + window) {
				if (start == ends.earliest + window && start < ends.latest) {
					start = ends.latest;
					continue;
				}
				if (GlobalState::observeCancellation(cancelled)) {
					return false;
				}
				Block probe;
				if (!readBlock(in, first, start + 16, probe)) {
					return false;
				}
				const auto lba = start++;
				if (!startsSet(probe, lba, continuation)) {
					continue;
				}
				SessionBounds next{.flat = true};
				std::vector<Block> candidate;
				const Track track{{0, count - lba, 2048, 0, lba * 2048}, lba};
				previous.push_back(track);
				if (readSet(in, {previous, lba, count - lba}, candidate, cancelled, &next)) {
					if (!fitsSet(in, previous.front(), capacity, candidate.size(), next)) {
						if (!in) {
							return false;
						}
						previous.pop_back();
						continue;
					}
					auto& prior = previous[previous.size() - 2];
					prior.layout.count = std::min(prior.layout.count, lba - prior.lba);
					// Later sessions may disambiguate a relative length by reusing its tail.
					// The next accepted start clips this range before it becomes historical.
					previous.back().layout.count = next.latest - lba;
					ends = next;
					start = ends.earliest;
					latest = std::move(candidate);
				} else {
					previous.pop_back();
				}
				if (!in) {
					return false;
				}
			}
			return true;
		}

	public:
		Image() = default;

		/** @brief Borrow the conversion's cancellation flag during embedded session validation. */
		explicit Image(std::atomic<bool>* cancelled) : validationCancelled(cancelled) {}

		/** @brief Inspect a completed flat extraction; change it only after confirming a later volume. */
		static bool finishFlat(const std::string& path, std::atomic<bool>* cancelled) {
			std::ifstream in(path, std::ios::binary | std::ios::ate);
			return finishStream(in, path, cancelled);
		}

		/** @brief Finalize only a freshly extracted output. Preserve write-only legacy extraction. */
		static bool finishExtraction(const std::string& path, std::atomic<bool>* cancelled) {
			std::ifstream in;
			posix::error() = 0;
			in.open(path, std::ios::binary | std::ios::ate);
			std::error_code ec;
			const bool writeOnly = !in && posix::error() == posix::kEACCES &&
				std::filesystem::is_regular_file(std::filesystem::symlink_status(path, ec));
			const bool ok = writeOnly || finishStream(in, path, cancelled);
			if (!GlobalState::observeCancellation(cancelled) && ok) {
				return true;
			}
			if (std::filesystem::is_regular_file(std::filesystem::symlink_status(path, ec))) {
				std::filesystem::remove(path, ec);
			}
			return false;
		}

	private:
		/** @brief Inspect the extracted stream before rewriting its initial descriptors. */
		static bool finishStream(std::ifstream& in, const std::string& path, std::atomic<bool>* cancelled) {
			const auto length = static_cast<std::streamoff>(in.tellg());
			if (length < 0) {
				return false;
			}
			if (length % 2048 || length / 2048 < 38 || length / 2048 > 450000) {
				return !GlobalState::observeCancellation(cancelled);
			}
			const auto count = static_cast<std::uint64_t>(length / 2048);
			const Track first{{0, count, 2048, 0, 0}, 0};
			std::vector<Block> original, latest;
			SessionBounds ends{.flat = true};
			if (!readSet(in, {std::span(&first, 1), 0, count}, original, cancelled, &ends)) {
				return in && !GlobalState::observeCancellation(cancelled);
			}
			if (!scanFlat(in, first, ends, original.size(), latest, cancelled)) {
				return false;
			}
			if (GlobalState::observeCancellation(cancelled)) {
				return false;
			}
			if (latest.empty()) {
				return true;
			}
			in.close();
			std::fstream out(path, std::ios::binary | std::ios::in | std::ios::out);
			const bool ok = out && writeSet(out, latest, cancelled);
			out.close();
			return ok && !out.fail();
		}

	public:
		/** @brief Validate all physical and disc ranges, for data tracks. */
		bool add(std::uint64_t base, std::uint64_t count, std::uint64_t lba, std::size_t stride,
			unsigned mode, std::uint64_t bytes) {
			if (entries >= 99 || !count || base < physicalEnd || base > bytes || lba < logicalEnd ||
				lba > 450000 || count > 450000 - lba || mode > 2) {
				return false;
			}
			if (!(mode == 1 && (stride == 2048 || stride == 2352 || stride == 2368 || stride == 2448)) || count > (bytes - base) / stride) {
				return false;
			}
			++entries;
			physicalEnd = base + count * stride;
			logicalEnd = lba + count;
			const auto offset = stride == 2048 ? 0u : 16u;
			tracks.push_back({{0, count, stride, offset, base}, lba});
			return true;
		}

	private:
		/** @brief Extend validation across adjacent continuations only within this session. */
		Volume session(std::size_t start, std::size_t stop) const {
			const auto lba = tracks[start].lba;
			auto end = lba + tracks[start].layout.count;
			auto next = start + 1;
			while (next < stop && tracks[next].lba == end) {
				end += tracks[next++].layout.count;
			}
			return {std::span(tracks).first(next), lba, end - lba};
		}

	public:
		/** @brief Only declared session starts supply descriptor sets. */
		bool validate(std::istream& in, std::span<const unsigned> sessionStarts) {
			if (sessionStarts.size() < 2 || tracks.size() < 2 || tracks.front().lba != 0 || !descriptors.empty() ||
				sessionStarts.front() || sessionStarts.back() >= tracks.size() ||
				std::ranges::adjacent_find(sessionStarts, std::greater_equal{}) != sessionStarts.end()) {
				return false;
			}
			std::vector<Block> set;
			std::size_t capacity = 0;
			for (std::size_t i = 0; i < sessionStarts.size(); ++i) {
				const bool last = i + 1 == sessionStarts.size();
				const auto volume = session(sessionStarts[i], last ? tracks.size() : sessionStarts[i + 1]);
				SessionBounds bounds;
				set.clear();
				if (!readSet(in, volume, set, validationCancelled, &bounds)) {
					return false;
				}
				if (!i) {
					capacity = set.size();
				} else if (last && !fitsSet(in, tracks.front(), capacity, set.size(), bounds)) {
					return false;
				}
			}
			descriptors = std::move(set);
			return true;
		}

		/** @brief Logical output size, including zero-filled intersession gaps. */
		std::size_t bytes() const {
			return tracks.empty() ? 0 : (tracks.back().lba + tracks.back().layout.count) * 2048;
		}

		/** @brief Keep file extents in place and expose the last session at sector 16. */
		bool copy(std::ifstream& in, std::ofstream& out, std::atomic<std::size_t>* completed,
			std::atomic<bool>* cancelled) const {
			auto buffer = std::make_unique_for_overwrite<char[]>(64 * (2448 + 2048));
			std::uint64_t next = 0;
			for (const auto& [layout, lba] : tracks) {
				const auto gap = (lba - next) * 2048;
				if (gap && !out.seekp(static_cast<std::streamoff>(gap), std::ios::cur)) {
					return false;
				}
				if (completed && gap) {
					completed->fetch_add(gap, std::memory_order_relaxed);
				}
				const auto raw = 64 * layout.stride;
				auto* payload = buffer.get() + (layout.offset ? raw : 0);
				if (!isocmd_legacy_sector::legacyCopy(in, out, layout, {buffer.get(), raw}, payload, completed, cancelled)) {
					return false;
				}
				next = lba + layout.count;
			}
			return writeSet(out, descriptors, cancelled);
		}
	};
} // namespace isocmd_sessions
