// SPDX-License-Identifier: GPL-3.0-or-later

/** @file sessions.cppm
 * @brief Restore absolute ISO 9660 block addresses across data sessions.
 */
export module isocmd.backend.converters.decoding.sessions;

import std;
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

		/** @brief Match both the root extent and its byte length against the on-disc self-entry. */
		static bool matchesRoot(std::istream& in, const Track& track, std::uint32_t root,
			std::uint32_t length) {
			Block directory;
			return readBlock(in, track, root - track.lba, directory) && directory[0] >= 34 &&
				(directory[25] & 2) && directory[32] == 1 && directory[33] == 0 &&
				isocmd_legacy_sector::legacyBothEndian(directory.data() + 2, 4) == root &&
				isocmd_legacy_sector::legacyBothEndian(directory.data() + 10, 4) == length;
		}

		/** @brief A recorded size can be either an absolute end or a session length. */
		struct FlatEnds {
			std::uint64_t earliest = 0;
			std::uint64_t latest = 0;
			std::uint64_t volumeEnd = 0;
		};

		/** @brief Validate reachable file and directory ranges against recorded data tracks. */
		struct DirectoryScan {
			std::span<const Track> previous;
			const Track& current;
			std::uint64_t limit;
			std::vector<bool> queued;
			std::vector<std::uint64_t> pending;

			/** @brief Resolve earlier references without treating intersession gaps as data. */
			const Track* locate(std::uint64_t lba) const {
				if (lba >= current.lba) {
					return &current;
				}
				const auto it = std::ranges::upper_bound(previous, lba, {}, &Track::lba);
				return it == previous.begin() ? nullptr : &*std::prev(it);
			}

			bool covered(std::uint64_t first, std::uint64_t end) const {
				while (first < end) {
					const auto* track = locate(first);
					if (!track || first >= track->lba + track->layout.count) {
						return false;
					}
					first = track->lba + track->layout.count;
				}
				return true;
			}

			/** @brief Check mandatory and optional Type L and Type M path table ranges. */
			bool pathTables(const Block& descriptor) {
				const auto bytes = isocmd_legacy_sector::legacyBothEndian(descriptor.data() + 132, 4);
				if (!bytes || *bytes < 10) {
					return false;
				}
				const auto blocks = (std::uint64_t(*bytes) + 2047) / 2048;
				for (unsigned offset : {140u, 144u, 148u, 152u}) {
					std::uint64_t first = 0;
					for (unsigned i = 0; i < 4; ++i) {
						first = (first << 8) | descriptor[offset + (offset < 148 ? 3 - i : i)];
					}
					if (!first && (offset == 144 || offset == 152)) {
						continue;
					}
					const auto end = first + blocks;
					if (!first || end > queued.size() || !covered(first, end)) {
						return false;
					}
					limit = std::max(limit, end);
				}
				return true;
			}

			/** @brief Queue each directory block once, including reused earlier directories. */
			bool record(const unsigned char* entry) {
				using isocmd_legacy_sector::legacyBothEndian;
				const auto extent = legacyBothEndian(entry + 2, 4);
				const auto length = legacyBothEndian(entry + 10, 4);
				if (!extent || !length) {
					return false;
				}
				if (!*length) {
					return true;
				}
				const auto first = std::uint64_t(*extent) + entry[1];
				const auto blocks = (std::uint64_t(*length) + 2047) / 2048;
				const auto unit = entry[26], gap = entry[27];
				if ((!unit && gap) || (unit && (entry[25] & 2))) {
					return false;
				}
				// Only gaps between file units occupy space, never a trailing gap.
				const auto end = first + blocks + (unit ? (blocks - 1) / unit * gap : 0);
				if (end > queued.size() || !covered(*extent, end)) {
					return false;
				}
				limit = std::max(limit, end);
				if (entry[25] & 2) {
					for (auto i = first; i < end; ++i) {
						if (!queued[i]) {
							queued[i] = true;
							pending.push_back(i);
						}
					}
				}
				return true;
			}

			bool inspect(const Block& block) {
				for (std::size_t i = 0; i < block.size() && block[i]; i += block[i]) {
					if (block[i] < 34 || block[i] > block.size() - i || !record(block.data() + i)) {
						return false;
					}
				}
				return true;
			}

			bool resolve(std::istream& in, const Block& descriptor, std::atomic<bool>* cancelled) {
				if (!pathTables(descriptor) || !record(descriptor.data() + 156)) {
					return false;
				}
				while (!pending.empty()) {
					Block block;
					const auto index = pending.back();
					pending.pop_back();
					const auto* track = locate(index);
					if (GlobalState::observeCancellation(cancelled) || !track ||
						!readBlock(in, *track, index - track->lba, block) ||
						!inspect(block)) {
						return false;
					}
				}
				return true;
			}
		};

		/** @brief Normalize the size for output and retain plausible ends for flat scans. */
		static bool normalizeSize(std::istream& in, const Track& track, Block& block, std::uint64_t size,
			std::uint64_t rootEnd, FlatEnds* ends, std::span<const Track> previous, std::atomic<bool>* cancelled) {
			const auto latest = size <= track.layout.count ? track.lba + size : size;
			auto earliest = size >= rootEnd ? size : latest;
			if (latest > track.lba + track.layout.count || rootEnd > latest) {
				return false;
			}
			if (!ends || track.lba) {
				DirectoryScan scan{previous, track, rootEnd, std::vector<bool>(latest), {}};
				if (!scan.resolve(in, block, cancelled)) {
					return false;
				}
				if (scan.limit > earliest) {
					earliest = latest;
				}
			}
			const auto limit = size == track.layout.count ? latest : earliest;
			if (limit > track.lba + track.layout.count || rootEnd > limit) {
				return false;
			}
			if (ends) {
				ends->earliest = std::max(ends->earliest, earliest);
				ends->latest = std::max(ends->latest, latest);
				ends->volumeEnd = std::max(ends->volumeEnd, limit);
			}
			for (unsigned i = 0; i < 4; ++i) {
				block[80 + i] = block[87 - i] = static_cast<unsigned char>(limit >> (8 * i));
			}
			return true;
		}

		/** @brief Require a fixed-length root directory record with the single zero identifier. */
		static bool validRootRecord(const unsigned char* record) {
			return record[0] == 34 && !record[1] && (record[25] & 2) && record[32] == 1 && !record[33];
		}

		/** @brief Bound the recorded volume and translate session-relative sizes. */
		static bool checkRoot(std::istream& in, const Track& track, Block& block, FlatEnds* ends,
			std::span<const Track> previous, std::atomic<bool>* cancelled) {
			using isocmd_legacy_sector::legacyBothEndian;
			const auto size = legacyBothEndian(block.data() + 80, 4);
			const auto root = legacyBothEndian(block.data() + 158, 4);
			const auto length = legacyBothEndian(block.data() + 166, 4);
			const auto end = track.lba + track.layout.count;
			if (!size || !root || !length || !*length || *size > end ||
				legacyBothEndian(block.data() + 128, 2) != 2048 || !validRootRecord(block.data() + 156)) {
				return false;
			}
			const auto rootEnd = *root + (std::uint64_t(*length) + 2047) / 2048;
			if (*root < track.lba + 18 || rootEnd > end || !matchesRoot(in, track, *root, *length)) {
				return false;
			}
			return normalizeSize(in, track, block, *size, rootEnd, ends, previous, cancelled);
		}

		/** @brief Read a complete descriptor set, including any supplementary volumes. */
		static bool readSet(std::istream& in, const Track& track, std::vector<Block>& set,
			std::atomic<bool>* cancelled, FlatEnds* ends = nullptr, std::span<const Track> previous = {}) {
			bool primary = false;
			for (unsigned i = 16; i < 64; ++i) {
				auto& block = set.emplace_back();
				if (!readBlock(in, track, i, block) || std::memcmp(block.data() + 1, "CD001\x01", 6)) {
					return false;
				}
				if (block[0] == 255) {
					return primary;
				}
				if (block[0] == 0) {
					continue;
				}
				if ((block[0] != 1 && block[0] != 2) || !checkRoot(in, track, block, ends, previous, cancelled)) {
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

		/** @brief Search a bounded window for each plausible end, skipping any space between windows. */
		static bool scanFlat(std::istream& in, const Track& first, FlatEnds ends,
			std::size_t capacity, std::vector<Block>& latest, std::atomic<bool>* cancelled) {
			constexpr std::uint64_t window = 16384;
			const auto count = first.layout.count;
			std::vector<Track> previous{first};
			previous.back().layout.count = ends.volumeEnd;
			auto start = ends.earliest;
			std::uint64_t skipUntil = 0;
			while (start + 18 < count && start < ends.latest + window) {
				if (start == ends.earliest + window && start < ends.latest) {
					start = ends.latest;
					continue;
				}
				if (GlobalState::observeCancellation(cancelled)) {
					return false;
				}
				if (start < skipUntil) {
					++start;
					continue;
				}
				Block probe;
				if (!readBlock(in, first, start + 16, probe)) {
					return false;
				}
				const auto lba = start++;
				if (probe[0] > 1 || std::memcmp(probe.data() + 1, "CD001\x01", 6)) {
					continue;
				}
				FlatEnds next;
				std::vector<Block> candidate;
				const Track track{{0, count - lba, 2048, 0, lba * 2048}, lba};
				if (readSet(in, track, candidate, cancelled, &next, previous)) {
					if (candidate.size() > capacity) {
						// Never reinterpret a suffix of this set as a separate session.
						skipUntil = lba + candidate.size();
						continue;
					}
					previous.back().layout.count = std::min(previous.back().layout.count, lba - previous.back().lba);
					previous.push_back(track);
					previous.back().layout.count = next.volumeEnd - lba;
					ends = next;
					start = ends.earliest;
					latest = std::move(candidate);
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
			FlatEnds ends;
			if (!readSet(in, first, original, cancelled, &ends)) {
				return in && !GlobalState::observeCancellation(cancelled);
			}
			if (!scanFlat(in, first, ends, original.size(), latest, cancelled)) {
				return false;
			}
			if (GlobalState::observeCancellation(cancelled)) return false;
			if (latest.empty()) return true;
			in.close();
			std::fstream out(path, std::ios::binary | std::ios::in | std::ios::out);
			const bool ok = out && writeSet(out, latest, cancelled);
			out.close();
			return ok && !out.fail();
		}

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

		/** @brief Check each intermediate session at its declared LBA, skipping continuation tracks. */
		bool validate(std::istream& in, std::span<const unsigned> sessionStarts) {
			if (sessionStarts.size() < 2 || tracks.size() < 2 || tracks.front().lba != 0 || !descriptors.empty()) {
				return false;
			}
			std::vector<Block> set;
			if (!readSet(in, tracks.front(), set, validationCancelled)) {
				return false;
			}
			const auto capacity = set.size();
			for (auto index : sessionStarts.subspan(1, sessionStarts.size() - 2)) {
				set.clear();
				if (index >= tracks.size() ||
					!readSet(in, tracks[index], set, validationCancelled, nullptr, std::span(tracks).first(index))) {
					return false;
				}
			}
			const auto finalStart = sessionStarts.back();
			return finalStart < tracks.size() && readSet(in, tracks[finalStart], descriptors, validationCancelled, nullptr,
				std::span(tracks).first(finalStart)) &&
				descriptors.size() <= capacity;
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
