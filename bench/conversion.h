// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Included by core.cpp after its module imports and timing helpers.
namespace {
	/** @brief Write a big-endian metadata field for a Nero image. */
	void bigEndian(std::string& data, std::size_t offset, std::uint64_t value, unsigned width) {
		while (width) {
			data[offset + --width] = static_cast<char>(value);
			value >>= 8;
		}
	}

	/** @brief Place one ETN2 data track after a nonzero offset and append a NER5 footer. */
	std::string neroImage(const std::string& payload) {
		constexpr unsigned offset = 4096;
		std::string image(offset, '\0');
		image += payload;
		const auto metadata = image.size();
		image.append("ETN2\0\0\0\x20", 8);
		const auto track = image.size();
		image.resize(track + 32, '\0');
		bigEndian(image, track, offset, 8);
		bigEndian(image, track + 8, payload.size(), 8);
		image.append("END!\0\0\0\0NER5", 12);
		image.resize(image.size() + 8);
		bigEndian(image, image.size() - 8, metadata, 8);
		return image;
	}

	/** @brief Pack Mode 1 payloads with the container's pregap, signature and header. */
	std::string rawImage(std::string_view format, const std::string& payload) {
		const auto skip = format == "b5i" || format == "cdi" ? 150u : 0u;
		const auto count = skip + payload.size() / 2048;
		std::string image(count * 2352, '\0');
		for (std::size_t i = 0; i < count; ++i) {
			const auto base = i * 2352;
			std::fill_n(image.data() + base + 1, 10, static_cast<char>(0xff));
			image[base + 15] = 1;
			if (i >= skip) {
				image.replace(base + 16, 2048, payload, (i - skip) * 2048, 2048);
			}
		}
		if (format == "b5i" || format == "bwi") {
			const bool bwi = format == "bwi";
			image.replace(2347, 5, bwi ? "\x90\0\xc1\0\x12" : "\x90\0\x48\0\xd8", 5);
			image[2352 + 13] = bwi ? 2 : 0;
			image[2352 + 14] = 1;
		} else if (format == "pdi") {
			image[13] = 2;
			image.insert(0, 304, '\0');
			image.replace(0, 16, "TTAFMPVOBCDIMG\x01\0", 16);
		}
		return image;
	}

	/** @brief Check every sector, including its position, after timing production conversion. */
	long long extractImage(std::string_view format, decltype(&convertCcdToIso) convert) {
		constexpr unsigned sectors = 4096;
		std::string payload(sectors * 2048, '\x5a');
		for (unsigned i = 0; i < sectors; ++i) {
			field(payload, i * 2048, i, 4);
		}
		constexpr unsigned descriptor = 16 * 2048;
		payload.replace(descriptor, 8, "\x01" "CD001\x01\0", 8);
		field(payload, descriptor + 80, sectors, 4);
		bigEndian(payload, descriptor + 84, sectors, 4);
		payload.replace(descriptor + 128, 4, "\0\x08\x08\0", 4);

		const auto source = "sample." + std::string(format);
		const std::string output = "converted.iso";
		put(source, format == "nrg" ? neroImage(payload) : rawImage(format, payload));
		std::atomic<std::size_t> bytes{};
		bool success = false;
		const auto elapsed = timed([&] { success = convert(source, output, &bytes, nullptr); });
		require(success && bytes == payload.size(), "conversion or progress mismatch");
		checkBlocks(output, payload, 1);
		return elapsed;
	}
}
