// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file nrg2iso.cpp
 * @brief Nero NRG track selection and ISO data extraction.
 */
// Modified for ISO Commander; modified version dated 2026-11-30.

module isocmd.backend.converters.api;

import std;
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

/**
 * @brief Estimate the ISO payload length from the NRG track boundaries.
 */
std::size_t estimateNrgIsoBytes(const std::string& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		return 0;
	}
	const auto track = nrgRange(in);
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
		const auto track = nrgRange(in);
		if (!track || track->size > std::numeric_limits<std::size_t>::max() ||
			GlobalState::observeCancellation(cancelled)) {
			return false;
		}
		std::ofstream out(outputFile, std::ios::binary | std::ios::trunc);
		if (!out) {
			return false;
		}
		created = true;
		const bool ok = copyNrg(in, out, *track, completedBytes, cancelled);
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
