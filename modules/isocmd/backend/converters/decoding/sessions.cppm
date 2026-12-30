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

	/** @brief A bounded set of CD sessions with one data track per session. */
	class Image {
		using Block = std::array<unsigned char, 2048>;
		std::vector<Track> tracks;
		std::vector<Block> descriptors;

		/** @brief Read one logical block without crossing a track boundary. */
		static bool readBlock(std::ifstream& in, const Track& track, std::uint64_t index, Block& block) {
			const auto& layout = track.layout;
			if (index >= layout.count) {
				return false;
			}
			const auto pos = layout.base + (layout.skip + index) * layout.stride + layout.offset;
			return in.seekg(static_cast<std::streamoff>(pos)) &&
				in.read(reinterpret_cast<char*>(block.data()), block.size());
		}

		/** @brief Verify the root address against its directory entry on disc. */
		static bool matchesRoot(std::ifstream& in, const Track& track, std::uint32_t root) {
			Block directory;
			return readBlock(in, track, root - track.lba, directory) && directory[0] >= 34 &&
				(directory[25] & 2) && directory[32] == 1 && directory[33] == 0 &&
				isocmd_legacy_sector::legacyBothEndian(directory.data() + 2, 4) == root;
		}

		/** @brief Bound the recorded volume and translate session-relative sizes. */
		static bool checkRoot(std::ifstream& in, const Track& track, Block& block) {
			using isocmd_legacy_sector::legacyBothEndian;
			const auto size = legacyBothEndian(block.data() + 80, 4);
			const auto root = legacyBothEndian(block.data() + 158, 4);
			const auto length = legacyBothEndian(block.data() + 166, 4);
			const auto end = track.lba + track.layout.count;
			if (!size || !root || !length || !*length || *size > end ||
				legacyBothEndian(block.data() + 128, 2) != 2048 || block[156] != 34 || block[157]) {
				return false;
			}
			// Some writers count only this session in the volume space size.
			const auto limit = *size <= track.layout.count ? track.lba + *size : *size;
			if (*root < track.lba + 18 || *root + (std::uint64_t(*length) + 2047) / 2048 > limit) {
				return false;
			}
			if (!matchesRoot(in, track, *root)) {
				return false;
			}
			for (unsigned i = 0; i < 4; ++i) {
				block[80 + i] = block[87 - i] = static_cast<unsigned char>(limit >> (8 * i));
			}
			return true;
		}

		/** @brief Read a complete descriptor set, including any supplementary volumes. */
		static bool readSet(std::ifstream& in, const Track& track, std::vector<Block>& set) {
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
				if ((block[0] != 1 && block[0] != 2) || !checkRoot(in, track, block)) {
					return false;
				}
				primary |= block[0] == 1;
			}
			return false;
		}

	public:
		/** @brief Reject overlapping physical ranges and implausible disc addresses. */
		bool append(Track track) {
			const auto& layout = track.layout;
			if (layout.stride > 2448 || layout.stride < 2048 || layout.offset > layout.stride - 2048 ||
				tracks.size() >= 99 || track.lba > 450000 || layout.count > 450000 - track.lba) {
				return false;
			}
			if (!tracks.empty()) {
				const auto& previous = tracks.back();
				const auto& last = previous.layout;
				if (track.lba < previous.lba + last.count ||
					layout.base < last.base + (last.skip + last.count) * last.stride) {
					return false;
				}
			} else if (track.lba) {
				return false;
			}
			tracks.push_back(track);
			return true;
		}

		/** @brief Never overwrite file data following the original descriptor area. */
		bool validate(std::ifstream& in) {
			if (tracks.size() < 2 || !descriptors.empty()) {
				return false;
			}
			std::vector<Block> first;
			return readSet(in, tracks.front(), first) && readSet(in, tracks.back(), descriptors) &&
				descriptors.size() <= first.size();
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
			out.seekp(16 * 2048);
			for (const auto& block : descriptors) {
				if (GlobalState::observeCancellation(cancelled) ||
					!out.write(reinterpret_cast<const char*>(block.data()), block.size())) {
					return false;
				}
			}
			return out.good();
		}
	};
} // namespace isocmd_sessions
