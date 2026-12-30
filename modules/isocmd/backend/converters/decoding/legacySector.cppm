// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file legacySector.cppm
 * @brief Sector layouts and payload extraction shared by legacy image converters.
 */
// Modified for ISO Commander; modified version dated 2026-12-20.
// Copyright (C) 2004,2005 Salvatore Santagati (B5I2ISO 0.2).
// Copyright (C) 2004 Salvatore Santagati (CDI2ISO 0.1).
// Copyright (C) 2005 Salvatore Santagati (PDI2ISO 0.1).
// Original GPL-2.0-or-later code ported under GPL-3.0-or-later.
// Shared ISO-only sector extraction infrastructure. See LICENSE for warranty terms.
export module isocmd.backend.converters.decoding.legacySector;

import std;
import isocmd.backend.infra.cancellation;

export namespace isocmd_legacy_sector {
	inline constexpr std::size_t legacyPayload = 2048;
	inline constexpr std::uint64_t legacyPregap = 150;

	/**
	 * @brief Raw sector synchronization pattern.
	 */
	inline constexpr std::string_view legacySync("\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00", 12);

	/**
	 * @brief Validated input geometry and number of output sectors.
	 */
	struct LegacySectorLayout {
		std::uint64_t skip, count;
		std::size_t stride, offset;

		/**
		 * @brief Byte offset before the first physical sector.
		 */
		std::uint64_t base = 0;

		/**
		 * @brief Return the ISO payload size for the validated sector layout.
		 */
		std::uint64_t outputBytes() const { return count * legacyPayload; }

		/** @brief Check raw Mode 1 or duplicated XA Form 1 subheaders. */
		bool validSector(const char* sector) const {
			if (offset != 8 && (std::string_view(sector, 12) != legacySync ||
				sector[15] != (offset == 24 ? 2 : 1))) {
				return false;
			}
			if (offset == 16) {
				return true;
			}
			const auto* xa = sector + offset - 8;
			return !(xa[2] & 0x20) && std::equal(xa, xa + 4, xa + 4);
		}

		/** @brief Validate raw sectors and copy their payloads to separate output storage. */
		std::size_t pack(std::span<const char> batch, char* payload) const {
			const auto available = batch.size() / stride;
			if (!offset) {
				return available;
			}
			for (std::size_t i = 0; i < available; ++i) {
				const char* sector = batch.data() + i * stride;
				if (!validSector(sector)) {
					return i;
				}
				std::copy_n(sector + offset, legacyPayload, payload + i * legacyPayload);
			}
			return available;
		}
	};

	/**
	 * @brief Reads an exact signature at a fixed byte offset without retaining stream errors.
	 */
	inline bool legacyMatches(std::ifstream& input, std::uint64_t position, std::string_view signature) {
		std::array<char, 16> bytes{};
		if (signature.size() > bytes.size()) {
			return false;
		}
		input.clear();
		input.seekg(static_cast<std::streamoff>(position));
		return input.read(bytes.data(), static_cast<std::streamsize>(signature.size())) &&
			std::string_view(bytes.data(), signature.size()) == signature;
	}

	/**
	 * @brief Reads the length of an opened input stream.
	 */
	inline std::uint64_t legacyLength(std::ifstream& input) {
		input.seekg(0, std::ios::end);
		const auto end = input.tellg();
		return end > 0 ? static_cast<std::uint64_t>(end) : 0;
	}

	/**
	 * @brief Reads an ISO 9660 both-endian integer and rejects inconsistent copies.
	 */
	inline std::optional<std::uint32_t> legacyBothEndian(const unsigned char* bytes, unsigned width) {
		std::uint32_t little = 0, big = 0;
		for (unsigned i = 0; i < width; ++i) {
			little |= std::uint32_t(bytes[i]) << (8 * i);
			big = (big << 8) | bytes[width + i];
		}
		if (little != big) {
			return {};
		}
		return little;
	}

	/**
	 * @brief Finds the first ISO 9660 descriptor or recognizes UDF in logical sectors 16–63.
	 */
	inline std::optional<std::uint64_t> legacyDescriptorStart(std::ifstream& input, const LegacySectorLayout& layout,
		bool& udf) {
		for (std::uint64_t i = 16; i < std::min<std::uint64_t>(layout.count, 64); ++i) {
			const auto pos = layout.base + (layout.skip + i) * layout.stride + layout.offset + 1;
			if (legacyMatches(input, pos, "CD001\x01")) {
				return i;
			}
			if (legacyMatches(input, pos, "NSR02\x01") || legacyMatches(input, pos, "NSR03\x01")) {
				udf = true;
			}
		}
		return {};
	}

	/**
	 * @brief Validates both-endian primary-volume fields and converts the size to payload sectors.
	 */
	inline std::optional<std::uint64_t> legacyPrimaryVolumeSectors(const std::array<unsigned char, 132>& descriptor,
		std::uint64_t sector, std::uint64_t count) {
		const auto blocks = legacyBothEndian(descriptor.data() + 80, 4);
		const auto blockSize = legacyBothEndian(descriptor.data() + 128, 2);
		if (!blocks || !blockSize || (*blockSize != 512 && *blockSize != 1024 && *blockSize != 2048)) {
			return {};
		}
		const auto sectors = (std::uint64_t(*blocks) * *blockSize + legacyPayload - 1) / legacyPayload;
		if (sectors <= sector || sectors > count) {
			return {};
		}
		return sectors;
	}

	/**
	 * @brief Validates the primary ISO volume, or recognizes UDF when the track end is known.
	 */
	inline std::optional<std::uint64_t> legacyVolumeSectors(std::ifstream& input, const LegacySectorLayout& layout,
		bool boundToVolume) {
		bool udf = false;
		const auto start = legacyDescriptorStart(input, layout, udf);
		// UDF recognition alone cannot establish the end of a footerless CDI track.
		if (!start) {
			if (udf && !boundToVolume) {
				return layout.count;
			}
			return {};
		}
		std::array<unsigned char, 132> descriptor{};
		for (std::uint64_t i = *start; i < layout.count; ++i) {
			input.clear();
			input.seekg(static_cast<std::streamoff>(layout.base + (layout.skip + i) * layout.stride + layout.offset));
			if (!input.read(reinterpret_cast<char*>(descriptor.data()), descriptor.size())) {
				return {};
			}
			if (std::string_view(reinterpret_cast<const char*>(descriptor.data() + 1), 6) != "CD001\x01") {
				return {};
			}
			if (descriptor[0] == 1) {
				return legacyPrimaryVolumeSectors(descriptor, i, layout.count);
			}
			if (descriptor[0] > 3) {
				return {};
			}
		}
		return {};
	}

	/**
	 * @brief Validates physical geometry and the declared volume; optionally bounds data with an
	 * unknown track end.
	 */
	inline std::optional<LegacySectorLayout> legacyLayout(std::ifstream& input, std::uint64_t bytes,
		std::uint64_t skip, std::size_t stride, std::uint64_t base = 0,
		bool boundToVolume = false) {
		if (bytes < base) {
			return {};
		}
		const auto sectors = (bytes - base) / stride;
		const std::size_t offset = stride == legacyPayload ? 0 : 16;
		if (sectors <= skip + 16 || (sectors - skip) > std::numeric_limits<std::size_t>::max() / legacyPayload) {
			return {};
		}
		LegacySectorLayout layout{skip, sectors - skip, stride, offset, base};
		const auto volume = legacyVolumeSectors(input, layout, boundToVolume);
		if (!volume) {
			return {};
		}
		if (boundToVolume) {
			layout.count = *volume;
		}
		return layout;
	}

	using LegacyDetector = std::optional<LegacySectorLayout>(*)(std::ifstream&);

	/**
	 * @brief Shares geometry detection between size estimation and conversion.
	 */
	inline std::size_t legacyEstimate(const std::string& path, LegacyDetector detect) {
		std::ifstream input(path, std::ios::binary);
		if (!input) {
			return 0;
		}
		const auto layout = detect(input);
		return layout ? static_cast<std::size_t>(layout->outputBytes()) : 0;
	}

	/**
	 * @brief Extract bounded batches, counting the valid prefix even on a malformed sector.
	 */
	inline bool legacyCopy(std::ifstream& input, std::ostream& output, const LegacySectorLayout& layout,
		std::span<char> buffer, char* payload, std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
		input.clear();
		input.seekg(static_cast<std::streamoff>(layout.base + layout.skip * layout.stride));
		const auto capacity = buffer.size() / layout.stride;
		if (!capacity) {
			return false;
		}
		for (auto remaining = layout.count; remaining > 0;) {
			if (GlobalState::observeCancellation(cancelled)) {
				return false;
			}
			const auto count = std::min<std::uint64_t>(remaining, capacity);
			input.read(buffer.data(), static_cast<std::streamsize>(count * layout.stride));
			const auto packed = layout.pack(buffer.first(static_cast<std::size_t>(input.gcount())), payload);
			if (!packed || GlobalState::observeCancellation(cancelled)) {
				return false;
			}
			const auto bytes = packed * legacyPayload;
			if (!output.write(payload, static_cast<std::streamsize>(bytes))) {
				return false;
			}
			if (completed) {
				completed->fetch_add(bytes, std::memory_order_relaxed);
			}
			if (packed != count) {
				return false;
			}
			remaining -= count;
		}
		return !GlobalState::observeCancellation(cancelled);
	}

	/** @brief Extract one validated legacy track using bounded storage. */
	inline bool legacyExtract(std::ifstream& input, std::ostream& output, const LegacySectorLayout& layout,
		std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
		constexpr std::size_t sectorsPerBatch = 64;
		const auto count = std::min<std::uint64_t>(layout.count, sectorsPerBatch);
		const auto bytes = count * layout.stride;
		// Cooked sectors already contain only payload. Raw sectors need a separate region.
		const auto extra = layout.offset ? count * legacyPayload : 0;
		auto buffer = std::make_unique_for_overwrite<char[]>(bytes + extra);
		char* payload = layout.offset ? buffer.get() + bytes : buffer.get();
		return legacyCopy(input, output, layout, {buffer.get(), bytes}, payload, completed, cancelled);
	}

	/** @brief Detect before opening the destination and clean up any incomplete output. */
	template<class Detector, class Copy>
	bool legacyRun(const std::string& path, const std::string& destination, Detector detect, Copy copy,
		std::atomic<bool>* cancelled) {
		if (GlobalState::observeCancellation(cancelled)) {
			return false;
		}
		std::error_code ec;
		if (std::filesystem::equivalent(path, destination, ec)) {
			return false;
		}
		std::ifstream input(path, std::ios::binary);
		if (!input) {
			return false;
		}
		const auto layout = detect(input);
		if (!layout || GlobalState::observeCancellation(cancelled)) {
			return false;
		}
		std::fstream output(destination, std::ios::in | std::ios::out | std::ios::binary | std::ios::trunc);
		if (!output) {
			return false;
		}
		bool ok = false;
		try {
			ok = copy(input, output, *layout);
		} catch (const std::exception&) {
			// Remove partial output on allocation failure, too.
		}
		output.close();
		if (ok && output && !GlobalState::observeCancellation(cancelled)) {
			return true;
		}
		std::filesystem::remove(destination, ec);
		return false;
	}

	/**
	 * @brief Runs a legacy sector extraction and removes incomplete output on failure.
	 */
	inline bool legacyConvert(const std::string& path, const std::string& destination, LegacyDetector detect,
		std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled,
		bool (*finish)(std::fstream&, std::atomic<bool>*) = nullptr) {
		const auto copy = [&](std::ifstream& input, std::fstream& output, const LegacySectorLayout& layout) {
			return legacyExtract(input, output, layout, completed, cancelled) && (!finish || finish(output, cancelled));
		};
		return legacyRun(path, destination, detect, copy, cancelled);
	}
} // namespace isocmd_legacy_sector
