// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file nrg2iso.cpp
 * @brief Nero NRG track selection and ISO data extraction.
 */
// Modified for ISO Commander; modified version dated 2026-11-30.

module isocmd.backend.converters.api;

import std;
import isocmd.backend.converters.decoding.sessions;
import isocmd.backend.infra.cancellation;

namespace fs = std::filesystem;

/**
 * Special thanks to Grégory Kokanosky (nrg2iso).
 */

/*
   29/04/2021 Nrg2Iso v0.4.1

   Copyright (C) 2003-2021 Gregory Kokanosky <gregory.kokanosky@free.fr>

   This program is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

/** NRG chunk layout reference: https://psx-spx.consoledev.net/dev/ps1/cdr/cdromfileformats/diskimages/ */
/** libcdio nrg.h also documents the 32-byte ETN2 variant and cooked mode 2. */
namespace {
	/** @brief Locate the payload by byte offset and length within the NRG image. */
	struct NrgRange { std::uint64_t offset, size; };
	constexpr std::uint64_t legacyOffset = 307200;

	/**
	 * @brief Decode a big-endian integer from an NRG metadata field.
	 */
	std::uint64_t nrgBe(std::span<const unsigned char> bytes) {
		std::uint64_t value = 0;
		for (std::size_t i = 0; i < bytes.size(); ++i) {
			value = (value << 8) | bytes[i];
		}
		return value;
	}

	/**
	 * @brief Read an exact byte range from the NRG stream at a specified offset.
	 */
	bool nrgRead(std::ifstream& in, std::uint64_t offset, std::span<unsigned char> bytes) {
		return in.seekg(static_cast<std::streamoff>(offset)) &&
			in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	}

	/**
	 * @brief Check for an ISO volume signature in a candidate data track.
	 */
	bool nrgIsoSignature(std::ifstream& in, std::uint64_t offset) {
		std::array<unsigned char, 8> bytes{};
		return nrgRead(in, offset + 16 * 2048, bytes) &&
			std::memcmp(bytes.data(), "\x01" "CD001" "\x01\x00", 8) == 0;
	}

	/**
	 * Read one cooked data track; raw/audio/multitrack layouts cannot be copied as ISO.
	 */
	/**
	 * @brief Extract the data range described by a disc-at-once track record.
	 */
	std::optional<NrgRange> nrgDao(std::ifstream& in, std::uint64_t pos, std::uint64_t size, std::size_t width) {
		if (size != 22 + 18 + 3 * width) {
			return {};
		}
		std::array<unsigned char, 64> bytes{};
		if (!nrgRead(in, pos, std::span(bytes).first(size))) {
			return {};
		}
		const auto entry = std::span(bytes).subspan(22);
		if (bytes[20] != bytes[21] || nrgBe(entry.subspan(12, 2)) != 2048 ||
			(entry[14] != 0 && entry[14] != 2)) {
			return {};
		}
		const auto pregap = nrgBe(entry.subspan(18, width));
		const auto start = nrgBe(entry.subspan(18 + width, width));
		const auto end = nrgBe(entry.subspan(18 + 2 * width, width));
		if (pregap > start || end <= start) {
			return {};
		}
		return NrgRange{start, end - start};
	}

	/**
	 * @brief Extract the data range described by a track-at-once record.
	 */
	std::optional<NrgRange> nrgTao(std::ifstream& in, std::uint64_t pos, std::uint64_t size, std::string_view id) {
		const std::size_t width = id == "ETN2" ? 8 : 4;
		if (id == "ETN2" ? (size != 28 && size != 32) : size != (id == "TINF" ? 12 : 20)) {
			return {};
		}
		std::array<unsigned char, 32> bytes{};
		if (!nrgRead(in, pos, std::span(bytes).first(size))) {
			return {};
		}
		const auto entry = std::span(bytes);
		const auto mode = nrgBe(entry.subspan(2 * width, 4));
		if (mode != 0 && mode != 2) {
			return {};
		}
		return NrgRange{nrgBe(entry.first(width)), nrgBe(entry.subspan(width, width))};
	}

	/**
	 * @brief Recognize supported NRG track metadata tags.
	 */
	bool isNrgTrackChunk(std::string_view id) {
		return id == "DAOI" || id == "DAOX" || id == "ETNF" || id == "ETN2" || id == "TINF";
	}

	/**
	 * @brief Interpret the track records in a supported metadata chunk.
	 */
	std::optional<NrgRange> nrgTrack(std::ifstream& in, std::uint64_t pos, std::uint64_t size,
		std::string_view id, std::uint64_t metadata) {
		const auto track = (id == "DAOI" || id == "DAOX")
			? nrgDao(in, pos, size, id == "DAOX" ? 8 : 4) : nrgTao(in, pos, size, id);
		if (!track || !track->size || track->size % 2048 || track->offset > metadata ||
			track->size > metadata - track->offset) {
			return {};
		}
		return track;
	}

	/**
	 * @brief Walk the NRG metadata chunks to locate a usable data track.
	 */
	std::optional<NrgRange> nrgChunks(std::ifstream& in, std::uint64_t pos, std::uint64_t end) {
		const auto metadata = pos;
		std::optional<NrgRange> track;
		while (pos <= end && end - pos >= 8) {
			std::array<unsigned char, 8> bytes{};
			if (!nrgRead(in, pos, bytes)) {
				return {};
			}
			const std::string_view id(reinterpret_cast<const char*>(bytes.data()), 4);
			const auto size = nrgBe(std::span(bytes).last(4));
			pos += 8;
			if (size > end - pos) {
				return {};
			}
			if (id == "END!") {
				return size == 0 && pos == end ? track : std::nullopt;
			}
			if (isNrgTrackChunk(id)) {
				if (track) {
					return {}; // multiple tracks/sessions are not plain ISO images
				}
				track = nrgTrack(in, pos, size, id, metadata);
				if (!track) {
					return {};
				}
			}
			pos += size;
		}
		return {};
	}

	/**
	 * @brief Resolve the extractable payload boundaries for an NRG image.
	 */
	std::optional<NrgRange> nrgRange(std::ifstream& in) {
		in.seekg(0, std::ios::end);
		const auto end = in.tellg();
		if (end < 12) {
			return {};
		}
		const auto size = static_cast<std::uint64_t>(end);
		std::array<unsigned char, 12> bytes{};
		if (!nrgRead(in, size - bytes.size(), bytes)) {
			return {};
		}
		const auto footer = std::span(bytes);
		if (std::memcmp(bytes.data(), "NER5", 4) == 0) {
			return nrgChunks(in, nrgBe(footer.last(8)), size - 12);
		}
		if (std::memcmp(bytes.data() + 4, "NERO", 4) == 0) {
			return nrgChunks(in, nrgBe(footer.last(4)), size - 8);
		}
		// Retain the old fixed-pregap path for footerless ISO data only.
		if (size < legacyOffset + 16 * 2048 + 8 || nrgIsoSignature(in, 0) ||
			!nrgIsoSignature(in, legacyOffset)) {
			return {};
		}
		return NrgRange{legacyOffset, size - legacyOffset};
	}

	/**
	 * @brief Copy the selected track range to the output while reporting progress.
	 */
	bool copyNrg(std::ifstream& in, std::ofstream& out, NrgRange track,
		std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
		if (!in.seekg(static_cast<std::streamoff>(track.offset))) {
			return false;
		}
		std::vector<char> buffer(1024 * 1024);
		while (track.size) {
			if (GlobalState::observeCancellation(cancelled)) {
				return false;
			}
			const auto n = static_cast<std::streamsize>(std::min<std::uint64_t>(track.size, buffer.size()));
			if (!in.read(buffer.data(), n) || GlobalState::observeCancellation(cancelled) ||
				!out.write(buffer.data(), n)) {
				return false;
			}
			track.size -= static_cast<std::uint64_t>(n);
			if (completed) {
				completed->fetch_add(static_cast<std::size_t>(n), std::memory_order_relaxed);
			}
		}
		return true;
	}
} // namespace

namespace nrg_multisession {
	/** @brief Locate the payload by byte offset and length within the NRG image. */
	struct NrgRange {
		std::uint64_t offset, size;
		std::optional<std::uint64_t> lba = {};
		unsigned stride = 2048, mode = 1;
	};

	/** @brief Translate Nero recording modes to CD sector geometry. */
	bool nrgMode(NrgRange& track, std::uint64_t mode) {
		switch (mode) {
			case 0: case 2: return true;
			case 5: track.stride = 2352; break;
			case 15: track.stride = 2448; break;
			default: return false;
		}
		return true;
	}

	/** @brief Parse DAO index 1 byte offsets independently of cue-sheet addresses. */
	std::optional<NrgRange> nrgDao(std::ifstream& in, std::uint64_t pos, std::size_t width) {
		std::array<unsigned char, 42> bytes{};
		if (!nrgRead(in, pos, std::span(bytes).first(18 + 3 * width))) {
			return {};
		}
		const auto entry = std::span(bytes);
		const auto pregap = nrgBe(entry.subspan(18, width));
		const auto start = nrgBe(entry.subspan(18 + width, width));
		const auto end = nrgBe(entry.subspan(18 + 2 * width, width));
		NrgRange track{start, end - start};
		if (pregap > start || end <= start || !nrgMode(track, entry[14]) ||
			nrgBe(entry.subspan(12, 2)) != track.stride) {
			return {};
		}
		return track;
	}

	/**
	 * @brief Extract the data range described by a track-at-once record.
	 */
	std::optional<NrgRange> nrgTao(std::ifstream& in, std::uint64_t pos, std::uint64_t size, std::string_view id) {
		const std::size_t width = id == "ETN2" ? 8 : 4;
		if (id == "ETN2" ? (size != 28 && size != 32) : size != (id == "TINF" ? 12 : 20)) {
			return {};
		}
		std::array<unsigned char, 32> bytes{};
		if (!nrgRead(in, pos, std::span(bytes).first(size))) {
			return {};
		}
		const auto entry = std::span(bytes);
		const auto mode = nrgBe(entry.subspan(2 * width, 4));
		NrgRange range{nrgBe(entry.first(width)), nrgBe(entry.subspan(width, width))};
		if (!nrgMode(range, mode)) {
			return {};
		}
		if (id != "TINF") {
			range.lba = nrgBe(entry.subspan(2 * width + 4, 4));
		}
		return range;
	}

	/**
	 * @brief Recognize supported NRG track metadata tags.
	 */
	bool isNrgTrackChunk(std::string_view id) {
		return id == "DAOI" || id == "DAOX" || id == "ETNF" || id == "ETN2" || id == "TINF";
	}

	/**
	 * @brief Interpret the track records in a supported metadata chunk.
	 */
	std::optional<NrgRange> nrgTrack(std::ifstream& in, std::uint64_t pos, std::uint64_t size,
		std::string_view id, std::uint64_t metadata) {
		const auto track = (id == "DAOI" || id == "DAOX")
			? nrgDao(in, pos, id == "DAOX" ? 8 : 4) : nrgTao(in, pos, size, id);
		if (!track || !track->size || track->size % track->stride || track->offset > metadata ||
			track->size > metadata - track->offset) {
			return {};
		}
		return track;
	}

	/** @brief Keep the legacy single-track path and require unambiguous multi-session geometry. */
	struct NrgTable {
		std::vector<NrgRange> tracks;
		unsigned declared = 0;
		std::vector<unsigned> sessionStarts;
		std::vector<std::uint64_t> addresses;

		/** @brief Decode a packed BCD minute, second and frame address. */
		static std::optional<unsigned> cueLba(const std::array<unsigned char, 8>& entry) {
			for (unsigned field : {5u, 6u, 7u}) {
				if ((entry[field] >> 4) > 9 || (entry[field] & 15) > 9) {
					return {};
				}
			}
			const auto bcd = [](unsigned n) { return 10 * (n >> 4) + (n & 15); };
			const auto frames = (bcd(entry[5]) * 60 + bcd(entry[6])) * 75 + bcd(entry[7]);
			if (frames < 150 || bcd(entry[6]) >= 60 || bcd(entry[7]) >= 75) {
				return {};
			}
			return frames - 150;
		}

		/** @brief Read index 1 addresses from CUES (BCD MSF) or CUEX (LBA). */
		bool cue(std::ifstream& in, std::uint64_t pos, std::uint64_t size, bool wide) {
			if (size % 8 || size > 8 * 1024) {
				return false;
			}
			for (std::uint64_t i = 0; i < size; i += 8) {
				std::array<unsigned char, 8> entry{};
				if (!nrgRead(in, pos + i, entry)) {
					return false;
				}
				if (!entry[1] || entry[1] == 0xaa || entry[2] != 1) {
					continue;
				}
				// Index 1 records must identify consecutive tracks in packed BCD.
				const auto number = addresses.size() + 1;
				if (number > 99 || entry[1] != (number / 10) * 16 + number % 10) {
					return false;
				}
				if (wide) {
					addresses.push_back(nrgBe(std::span(entry).last(4)));
				} else {
					const auto lba = cueLba(entry);
					if (!lba) {
						return false;
					}
					addresses.push_back(*lba);
				}
			}
			return true;
		}

		/** @brief Locate the first record and reject ambiguous table widths. */
		static std::uint64_t recordWidth(std::ifstream& in, std::string_view id,
			std::uint64_t& pos, std::uint64_t& size) {
			if (id == "DAOI" || id == "DAOX") {
				std::array<unsigned char, 22> header{};
				if (size < 22 || !nrgRead(in, pos, header) || header[21] < header[20]) {
					return 0;
				}
				pos += 22;
				size -= 22;
				const auto width = id == "DAOX" ? 42u : 30u;
				return size == width * (1 + header[21] - header[20]) ? width : 0;
			}
			if (id != "ETN2") {
				return id == "ETNF" ? 20 : 12;
			}
			if (size % 28 == 0 && size % 32 == 0) {
				return 0;
			}
			return size % 32 == 0 ? 32 : 28;
		}

		/** @brief Accumulate declared tracks and their physical ranges. */
		bool add(std::ifstream& in, std::uint64_t pos, std::uint64_t size, std::string_view id,
			std::uint64_t metadata) {
			if (id == "SINF") {
				std::array<unsigned char, 4> count{};
				if (size != 4 || !nrgRead(in, pos, count) || !nrgBe(count) || nrgBe(count) > 99 - declared) {
					return false;
				}
				sessionStarts.push_back(declared);
				declared += static_cast<unsigned>(nrgBe(count));
				return true;
			}
			if (id == "CUEX" || id == "CUES") {
				return cue(in, pos, size, id == "CUEX");
			}
			if (!isNrgTrackChunk(id)) {
				return true;
			}
			const auto width = recordWidth(in, id, pos, size);
			if (!width || !size || size % width || size / width > 99 - tracks.size()) {
				return false;
			}
			for (std::uint64_t i = 0; i < size; i += width) {
				const auto track = nrgTrack(in, pos + i, width, id, metadata);
				if (!track) {
					return false;
				}
				tracks.push_back(*track);
			}
			return true;
		}

		/** @brief Require agreement when both TAO and cue records supply an LBA. */
		std::optional<std::uint64_t> address(std::size_t i) const {
			const auto lba = tracks[i].lba;
			if (addresses.empty()) {
				return lba;
			}
			if (lba && *lba != addresses[i]) {
				return {};
			}
			return addresses[i];
		}

		/** @brief Map each data track to its advertised disc address. */
		std::optional<NrgRange> resolve(std::ifstream& in, isocmd_sessions::Image& image) const {
			if (sessionStarts.size() < 2 || tracks.size() < 2 || declared != tracks.size()) {
				return {};
			}
			
			if (!addresses.empty() && addresses.size() != tracks.size()) {
				return {};
			}
			for (std::size_t i = 0; i < tracks.size(); ++i) {
				const auto& track = tracks[i];
				const auto lba = address(i);
				if (!lba || !image.add(track.offset, track.size / track.stride, *lba, track.stride,
					track.mode, track.offset + track.size)) {
					return {};
				}
			}
			if (!image.validate(in, sessionStarts)) {
				return {};
			}
			return NrgRange{0, image.bytes()};
		}
	};

	/** @brief Validate the full chunk chain before using any session. */
	std::optional<NrgRange> nrgChunks(std::ifstream& in, std::uint64_t pos, std::uint64_t end,
		isocmd_sessions::Image& image) {
		const auto metadata = pos;
		NrgTable table;
		while (pos <= end && end - pos >= 8) {
			std::array<unsigned char, 8> bytes{};
			if (!nrgRead(in, pos, bytes)) {
				return {};
			}
			const std::string_view id(reinterpret_cast<const char*>(bytes.data()), 4);
			const auto size = nrgBe(std::span(bytes).last(4));
			pos += 8;
			if (size > end - pos) {
				return {};
			}
			if (id == "END!") {
				return size == 0 && pos == end ? table.resolve(in, image) : std::nullopt;
			}
			if (!table.add(in, pos, size, id, metadata)) {
				return {};
			}
			pos += size;
		}
		return {};
	}

	/**
	 * @brief Resolve the extractable payload boundaries for an NRG image.
	 */
	std::optional<NrgRange> nrgRange(std::ifstream& in, isocmd_sessions::Image& image) {
		in.seekg(0, std::ios::end);
		const auto end = in.tellg();
		if (end < 12) {
			return {};
		}
		const auto size = static_cast<std::uint64_t>(end);
		std::array<unsigned char, 12> bytes{};
		if (!nrgRead(in, size - bytes.size(), bytes)) {
			return {};
		}
		const auto footer = std::span(bytes);
		if (std::memcmp(bytes.data(), "NER5", 4) == 0) {
			return nrgChunks(in, nrgBe(footer.last(8)), size - 12, image);
		}
		if (std::memcmp(bytes.data() + 4, "NERO", 4) == 0) {
			return nrgChunks(in, nrgBe(footer.last(4)), size - 8, image);
		}
		return {};
	}
} // namespace nrg_multisession


namespace {
	/** @brief Count explicit session declarations without interpreting track geometry. */
	bool nrgMultipleSessions(std::ifstream& in, std::uint64_t pos, std::uint64_t end) {
		unsigned sessions = 0;
		while (pos <= end && end - pos >= 8) {
			std::array<unsigned char, 8> header{};
			if (!nrgRead(in, pos, header)) return false;
			const std::string_view id(reinterpret_cast<const char*>(header.data()), 4);
			const auto size = nrgBe(std::span(header).last(4));
			pos += 8;
			if (size > end - pos) return false;
			if (id == "END!") return size == 0 && pos == end && sessions > 1;
			if (id == "SINF" && size == 4) {
				std::array<unsigned char, 4> count{};
				if (!nrgRead(in, pos, count)) return false;
				if (nrgBe(count) > 0 && nrgBe(count) <= 99) ++sessions;
			}
			pos += size;
		}
		return false;
	}

	bool nrgDeclaresMultipleSessions(std::ifstream& in) {
		in.seekg(0, std::ios::end);
		const auto end = in.tellg();
		if (end < 12) return false;
		const auto size = static_cast<std::uint64_t>(end);
		std::array<unsigned char, 12> bytes{};
		if (!nrgRead(in, size - bytes.size(), bytes)) return false;
		const auto footer = std::span(bytes);
		if (std::memcmp(bytes.data(), "NER5", 4) == 0)
			return nrgMultipleSessions(in, nrgBe(footer.last(8)), size - 12);
		if (std::memcmp(bytes.data() + 4, "NERO", 4) == 0)
			return nrgMultipleSessions(in, nrgBe(footer.last(4)), size - 8);
		return false;
	}

	/** @brief Explicit multisession metadata takes precedence over legacy extraction. */
	std::optional<NrgRange> resolveNrgRange(std::ifstream& in, isocmd_sessions::Image& image) {
		const bool multiple = nrgDeclaresMultipleSessions(in);
		in.clear();
		if (!multiple) return nrgRange(in);
		if (nrg_multisession::nrgRange(in, image)) return NrgRange{0, image.bytes()};
		return {};
	}

} // namespace

/**
 * @brief Estimate the ISO payload length from the NRG track boundaries.
 */
std::size_t estimateNrgIsoBytes(const std::string& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		return 0;
	}
	isocmd_sessions::Image image;
	const auto track = resolveNrgRange(in, image);
	return track && track->size <= std::numeric_limits<std::size_t>::max()
		? static_cast<std::size_t>(track->size) : 0;
}

/**
 * @brief Extract the selected NRG track into an ISO file.
 */
bool convertNrgToIso(const std::string& inputFile, const std::string& outputFile,
	std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled) {
	if (GlobalState::observeCancellation(cancelled)) {
		return false;
	}
	std::error_code ec;
	if (fs::equivalent(inputFile, outputFile, ec)) {
		return false;
	}
	bool created = false;
	try {
		std::ifstream in(inputFile, std::ios::binary);
		if (!in) {
			return false;
		}
		isocmd_sessions::Image image(cancelled);
		const auto track = resolveNrgRange(in, image);
		if (!track || track->size > std::numeric_limits<std::size_t>::max() ||
			GlobalState::observeCancellation(cancelled)) {
			return false;
		}
		std::ofstream out(outputFile, std::ios::binary | std::ios::trunc);
		if (!out) {
			return false;
		}
		created = true;
		const bool ok = image.bytes() ? image.copy(in, out, completedBytes, cancelled)
			: copyNrg(in, out, *track, completedBytes, cancelled);
		out.close();
		if (ok && out && !GlobalState::observeCancellation(cancelled)) {
			return true;
		}
	} catch (const std::exception&) {
		// Use the existing conversion status reporting path.
	}
	if (created) {
		fs::remove(outputFile, ec);
	}
	return false;
}
