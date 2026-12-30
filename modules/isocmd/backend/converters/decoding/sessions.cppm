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

	/** @brief Ordered CD data tracks with audio and pregaps omitted. */
	class Image {
		using Block = std::array<unsigned char, 2048>;
		std::vector<Track> tracks;
		std::uint64_t physicalEnd = 0, logicalEnd = 0;
		unsigned entries = 0;
		std::vector<Block> descriptors;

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

		/** @brief Verify the root address against its directory entry on disc. */
		static bool matchesRoot(std::istream& in, const Track& track, std::uint32_t root) {
			Block directory;
			return readBlock(in, track, root - track.lba, directory) && directory[0] >= 34 &&
				(directory[25] & 2) && directory[32] == 1 && directory[33] == 0 &&
				isocmd_legacy_sector::legacyBothEndian(directory.data() + 2, 4) == root;
		}

		/** @brief Follow directory blocks once, including nested files but excluding earlier sessions. */
		struct DirectoryScan {
			std::vector<bool> queued;
			std::vector<std::uint64_t> pending;

			void enqueue(std::uint64_t begin, std::uint64_t end) {
				for (auto i = begin; i < end && !queued[i]; ++i) {
					queued[i] = true;
					pending.push_back(i);
				}
			}

			/** @brief A nonempty extent beyond the absolute limit requires a session-relative size. */
			bool exceeds(const Block& block, std::uint64_t start, std::uint64_t limit) {
				using isocmd_legacy_sector::legacyBothEndian;
				for (std::size_t i = 0; i < block.size() && block[i]; i += block[i]) {
					const auto* entry = block.data() + i;
					if (entry[0] < 34 || i + entry[0] > block.size()) {
						break;
					}
					const auto extent = legacyBothEndian(entry + 2, 4);
					const auto length = legacyBothEndian(entry + 10, 4);
					if (!extent || !length || !*length) {
						continue;
					}
					const auto begin = std::uint64_t(*extent) + entry[1];
					const auto end = begin + (std::uint64_t(*length) + 2047) / 2048;
					if (end > limit) {
						return true;
					}
					if ((entry[25] & 2) && begin >= start) {
						enqueue(begin - start, end - start);
					}
				}
				return false;
			}
		};

		/** @brief Resolve ambiguous padded flat sessions from recorded extents, not trailing bytes. */
		static std::uint64_t volumeLimit(std::istream& in, const Track& track, std::uint32_t size,
			std::uint32_t root, std::uint64_t rootEnd, bool flat) {
			if (!track.lba || size > track.layout.count) {
				return size;
			}
			if (!flat || size < rootEnd) {
				return track.lba + size;
			}
			// An absolute end can equal the remaining length in a chain of equal-sized sessions.
			// Keep the relative interpretation unless another descriptor could follow the absolute end.
			if (size == track.layout.count && !nextStart(in, size, track.lba + size, nullptr)) {
				return track.lba + size;
			}
			DirectoryScan scan{std::vector<bool>(size - track.lba), {}};
			scan.enqueue(root - track.lba, rootEnd - track.lba);
			Block block;
			while (!scan.pending.empty()) {
				const auto index = scan.pending.back();
				scan.pending.pop_back();
				if (GlobalState::g_operationCancelled.load() || !readBlock(in, track, index, block)) {
					return 0;
				}
				if (scan.exceeds(block, track.lba, size)) {
					return track.lba + size;
				}
			}
			return size;
		}

		/** @brief Bound the recorded volume and translate session-relative sizes. */
		static bool checkRoot(std::istream& in, const Track& track, Block& block, bool flat) {
			using isocmd_legacy_sector::legacyBothEndian;
			const auto size = legacyBothEndian(block.data() + 80, 4);
			const auto root = legacyBothEndian(block.data() + 158, 4);
			const auto length = legacyBothEndian(block.data() + 166, 4);
			const auto end = track.lba + track.layout.count;
			if (!size || !root || !length || !*length || *size > end ||
				legacyBothEndian(block.data() + 128, 2) != 2048 || block[156] != 34 || block[157]) {
				return false;
			}
			const auto rootEnd = *root + (std::uint64_t(*length) + 2047) / 2048;
			if (*root < track.lba + 18 || rootEnd > end || !matchesRoot(in, track, *root)) {
				return false;
			}
			const auto limit = volumeLimit(in, track, *size, *root, rootEnd, flat);
			if (limit > end || rootEnd > limit) {
				return false;
			}
			for (unsigned i = 0; i < 4; ++i) {
				block[80 + i] = block[87 - i] = static_cast<unsigned char>(limit >> (8 * i));
			}
			return true;
		}

		/** @brief Read a complete descriptor set, including any supplementary volumes. */
		static bool readSet(std::istream& in, const Track& track, std::vector<Block>& set, bool flat = false) {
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
				if ((block[0] != 1 && block[0] != 2) || !checkRoot(in, track, block, flat)) {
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

		/** @brief Search sector boundaries beyond the declared volume, including nonzero gaps. */
		static std::uint64_t nextStart(std::istream& in, std::uint64_t end, std::uint64_t count,
			std::atomic<bool>* cancelled) {
			if (end + 19 > count) {
				return 0;
			}
			in.seekg(static_cast<std::streamoff>(end * 2048));
			const auto limit = std::min(count, end + 16384);
			std::array<unsigned char, 32 * 2048> buffer;
			for (auto sector = end; sector < limit;) {
				const auto batch = std::min<std::uint64_t>(32, limit - sector);
				if (GlobalState::observeCancellation(cancelled) ||
					!in.read(reinterpret_cast<char*>(buffer.data()), batch * 2048)) {
					return 0;
				}
				for (std::size_t i = 0; i < batch; ++i, ++sector) {
					const auto* block = buffer.data() + i * 2048;
					if (sector >= end + 16 && block[0] <= 1 && !std::memcmp(block + 1, "CD001\x01", 6)) {
						return sector - 16;
					}
				}
			}
			return 0;
		}

		/** @brief Obtain the adjusted end of a validated primary descriptor. */
		static std::uint64_t volumeEnd(const std::vector<Block>& set) {
			for (const auto& block : set) {
				if (block[0] == 1) {
					return *isocmd_legacy_sector::legacyBothEndian(block.data() + 80, 4);
				}
			}
			return 0;
		}

		/** @brief Follow increasing addresses and apply the final set only after validation. */
		static bool followSessions(std::fstream& file, std::vector<Block>& set, std::uint64_t count,
			std::atomic<bool>* cancelled) {
			const auto room = set.size();
			unsigned sessions = 1;
			while (const auto start = nextStart(file, volumeEnd(set), count, cancelled)) {
				set.clear();
				const Track track{{0, count - start, 2048, 0, start * 2048}, start};
				if (++sessions > 99 || !readSet(file, track, set, true) || set.size() > room) {
					return false;
				}
			}
			return file.good() && !GlobalState::observeCancellation(cancelled) &&
				(sessions == 1 || writeSet(file, set, cancelled));
		}

		/** @brief Only raw sectors carry audio. A 2336-byte sector starts at the XA subheader. */
		static bool validStride(std::size_t stride, unsigned mode) {
			return stride == 2352 || stride == 2368 || stride == 2448 ||
				(stride == 2048 && mode) || (stride == 2336 && mode == 2);
		}

	public:
		/** @brief Expose appended ISO sessions when decoding already preserves disc addresses.
		 * Only inspect the open output. Unrelated payloads retain their original bytes.
		 */
		static bool finishFlat(std::fstream& file, std::atomic<bool>* cancelled) {
			if (GlobalState::observeCancellation(cancelled) || !file.seekg(0, std::ios::end)) {
				return false;
			}
			const auto length = file.tellg();
			if (length < 0) {
				return false;
			}
			const auto bytes = static_cast<std::uint64_t>(length);
			const auto count = bytes / 2048;
			if (bytes % 2048 || count < 38 || count > 450000) {
				return true;
			}
			std::vector<Block> set;
			if (!readSet(file, {{0, count, 2048, 0}, 0}, set, true)) {
				return file.good();
			}
			return followSessions(file, set, count, cancelled);
		}

		/** @brief Validate all physical and disc ranges, including tracks skipped as audio. */
		bool add(std::uint64_t base, std::uint64_t count, std::uint64_t lba, std::size_t stride,
			unsigned mode, std::uint64_t bytes) {
			if (entries >= 99 || !count || base < physicalEnd || base > bytes || lba < logicalEnd ||
				lba > 450000 || count > 450000 - lba || mode > 2) {
				return false;
			}
			if (!validStride(stride, mode) || count > (bytes - base) / stride) {
				return false;
			}
			++entries;
			physicalEnd = base + count * stride;
			logicalEnd = lba + count;
			if (mode) {
				const auto offset = stride == 2048 ? 0u : stride == 2336 ? 8u : mode == 1 ? 16u : 24u;
				tracks.push_back({{0, count, stride, offset, base}, lba});
			}
			return true;
		}

		/** @brief Require a complete data volume and enough room for the visible descriptors. */
		bool validate(std::istream& in) {
			if (tracks.empty() || !descriptors.empty()) {
				return false;
			}
			auto& first = tracks.front();
			if (!readSet(in, tracks.back(), descriptors)) {
				// Some single data tracks following audio contain a self-contained ISO.
				if (tracks.size() != 1 || !first.lba || !in.good()) {
					return false;
				}
				first.lba = 0;
				descriptors.clear();
				return readSet(in, first, descriptors);
			}
			if (first.lba) {
				return 16 + descriptors.size() <= first.lba;
			}
			if (tracks.size() == 1) {
				return true;
			}
			std::vector<Block> original;
			return readSet(in, first, original) && descriptors.size() <= original.size();
		}

		/** @brief Logical output size, including zero-filled intersession gaps. */
		std::size_t bytes() const {
			return tracks.empty() ? 0 : (tracks.back().lba + tracks.back().layout.count) * 2048;
		}

		/** @brief Keep file extents in place and expose the last session at sector 16. */
		bool copy(std::istream& in, std::ostream& out, std::atomic<std::size_t>* completed,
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
