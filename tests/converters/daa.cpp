// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"

import isocmd.backend.ops.convert;
import isocmd.backend.converters.api;
import isocmd.backend.ops.shared.results;
import isocmd.frontend.common.output.verbose;
import isocmd.backend.infra.cancellation;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.converters.shared.sizeEstimation;
import isocmd.backend.converters.daa2iso;

#include "fixtures.h"

namespace isocmd_tests {
	/**
	 * @brief Computes the fixture header CRC-32 independently of the converter.
	 */
	static std::uint32_t daaFixtureHeaderCrc(std::string_view header) {
		std::uint32_t crc = 0xffffffffu;
		for (const unsigned char byte : header) {
			crc ^= byte;
			for (int bit = 0; bit < 8; ++bit) {
				crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
			}
		}
		return crc ^ 0xffffffffu;
	}

	/**
	 * @brief Writes a version-specific chunk index and appends its encoded data.
	 */
	static void appendDaaFixtureChunk(std::string& fixture, std::size_t pos, bool modern,
		const std::string& data, unsigned type) {
		if (modern) {
			CHECK(data.size() >= 5 && data.size() - 5 < (1u << 14));
			fixtureLE(fixture, pos, (data.size() - 5) | (type << 14), 2);
		} else {
			fixture[pos] = static_cast<char>(data.size() >> 16);
			fixtureLE(fixture, pos + 1, data.size(), 2);
		}
		fixture += data;
	}

	/**
	 * @brief Builds a single-volume DAA/GBI fixture with version-specific chunk indexes.
	 */
	std::string makeDaaFixture(bool modern, bool gbi,
		const std::vector<std::pair<std::string, unsigned>>& chunks,
		std::size_t isoSize, bool invalidLzmaProperties) {
		constexpr std::size_t headerSize = 76, chunkSize = 16384;
		const std::size_t indexSize = chunks.size() * (modern ? 2 : 3);
		std::string fixture(headerSize + indexSize, '\0');
		fixture.replace(0, 3, gbi ? "GBI" : "DAA");
		fixtureLE(fixture, 16, headerSize, 4);
		fixtureLE(fixture, 20, modern ? 0x110 : 0x100, 4);
		fixtureLE(fixture, 24, fixture.size(), 4);
		fixtureLE(fixture, 28, 1, 4);
		fixtureLE(fixture, 36, modern ? 0x100001 : chunkSize, 4);
		fixtureLE(fixture, 40, isoSize, 8);
		if (modern) {
			fixture[61] = (4 << 3) | 2; // 14 length bits + 2 type bits.
			fixture.replace(63, 5, "\x5d\x00\x00\x01\x00", 5); // LZMA1, 64 KiB dictionary.
			if (invalidLzmaProperties) {
				fixture[63] = static_cast<char>(0xff);
			}
		}
		for (std::size_t i = 0; i < chunks.size(); ++i) {
			const auto& [data, type] = chunks[i];
			const auto pos = headerSize + i * (modern ? 2 : 3);
			appendDaaFixtureChunk(fixture, pos, modern, data, type);
		}
		fixtureLE(fixture, 48, fixture.size(), 8);
		const auto crc = daaFixtureHeaderCrc(std::string_view(fixture).substr(0, 72));
		fixtureLE(fixture, 72, crc, 4);
		if (gbi) {
			for (std::size_t i = headerSize; i < headerSize + indexSize; ++i) {
				fixture[i] = static_cast<char>((static_cast<unsigned char>(fixture[i]) ^ (indexSize >> 2)) + (crc & 0xff));
			}
		}
		return fixture;
	}

	/**
	 * @brief Checks that multiple continuation volumes can be read across chunk boundaries.
	 */
	static void checkDaaVolumes(const fs::path& directory, const fs::path& output,
		const std::string& fixture, const std::string& expected) {
		std::string volumeHeader(76, '\0');
		volumeHeader.replace(0, 7, "DAA VOL");
		fixtureLE(volumeHeader, 16, volumeHeader.size(), 4);
		const auto firstEnd = fixture.size() / 4;
		const auto secondEnd = fixture.size() * 3 / 4;
		for (const auto& names : std::array<std::array<std::string_view, 3>, 3>{{
			{"split.daa", "split.d00", "split.d01"},
			{"part001.daa", "part002.daa", "part003.daa"},
			{"disk01.daa", "disk02.daa", "disk03.daa"},
		}}) {
			const auto first = directory / names[0];
			const auto second = directory / names[1];
			const auto third = directory / names[2];
			writeFile(first, fixture.substr(0, firstEnd));
			CHECK(estimateConversionBatchBytes({first.string()}, ImageFormat::Daa) == expected.size());
			writeFile(second, volumeHeader + fixture.substr(firstEnd, secondEnd - firstEnd));
			writeFile(third, volumeHeader + fixture.substr(secondEnd));
			std::atomic<std::size_t> completed{0};
			CHECK(convertDaaToIso(first.string(), output.string(), &completed));
			CHECK(readFile(output) == expected && completed.load() == expected.size());
			fs::remove(output);
			fs::remove(third);
			completed = 0;
			CHECK(!convertDaaToIso(first.string(), output.string(), &completed));
			CHECK(!fs::exists(output));
		}
	}

	/**
	 * @brief Reads Linux's peak resident memory in KiB when procfs is available.
	 */
	static std::optional<std::size_t> peakResidentKiB() {
		std::ifstream status("/proc/self/status");
		std::string line;
		while (std::getline(status, line)) {
			if (line.starts_with("VmHWM:")) {
				std::istringstream value(line.substr(6));
				std::size_t kib;
				if (value >> kib) {
					return kib;
				}
				break;
			}
		}
		return std::nullopt;
	}

	/**
	 * @brief Exercises truncated header-sized buffers and invalid DEFLATE references.
	 */
	void checkDaaMalformedSizes(const fs::path& input, const fs::path& output) {
		constexpr std::uint32_t largeSize = 128u * 1024 * 1024;
		const auto checkFailure = [&](std::string fixture) {
			fixtureLE(fixture, 72, daaFixtureHeaderCrc(std::string_view(fixture).substr(0, 72)), 4);
			writeFile(input, fixture);
			std::atomic<std::size_t> completed{0};
			const auto before = peakResidentKiB();
			CHECK(!convertDaaToIso(input.string(), output.string(), &completed));
			CHECK(completed.load() == 0 && !fs::exists(output));
			const auto after = peakResidentKiB();
			// Allow ample room for allocator and sanitizer overhead, but catch
			// eagerly touching all 128 MiB of a malformed header-sized buffer.
			if (before && after) {
				CHECK(*after <= *before + 96u * 1024);
			}
		};
		// No actual index bytes, despite the large declared extent.
		auto index = makeDaaFixture(false, false, {}, 16384);
		fixtureLE(index, 24, index.size() + largeSize, 4);
		checkFailure(index);
		// A large declared output chunk with missing compressed payload.
		auto chunk = makeDaaFixture(false, false, {{std::string(5, '\0'), 1}}, 16384);
		fixtureLE(chunk, 36, largeSize, 4);
		chunk.resize(79);
		checkFailure(chunk);
		// A large declared output chunk with a present but invalid payload.
		chunk = makeDaaFixture(false, false, {{std::string(1, '\x07'), 1}}, 16384);
		fixtureLE(chunk, 36, largeSize, 4);
		checkFailure(chunk);
		// A compressed v1.10 index declares far more input than exists.
		auto compressed = makeDaaFixture(true, false, {}, 16384);
		fixtureLE(compressed, 36, 0x104001, 4);
		fixtureLE(compressed, 57, largeSize, 4);
		checkFailure(compressed);
		// Fixed DEFLATE match before any literal: must not read unwritten output.
		checkFailure(makeDaaFixture(false, false, {{fixtureHex("030200"), 1}}, 3));
	}

	/**
	 * @brief Rejects malformed Huffman trees and truncated DEFLATE streams safely.
	 */
	void checkMalformedDaaDeflate(const fs::path& input, const fs::path& output) {
		constexpr std::array<std::string_view, 5> invalid{{
			"05000000",     // Empty dynamic code-length tree (previous out-of-bounds lookup).
			"05000224",     // Repeat a previous code length before one exists.
			"05009204",     // Oversubscribed code-length tree.
			"050080e4ff1f", // Repeat beyond the declared number of code lengths.
			"7304",         // Fixed-Huffman stream missing its end-of-block code.
		}};
		for (const auto hex : invalid) {
			const auto stream = fixtureHex(hex);
			writeFile(input, makeDaaFixture(false, false, {{stream, 1}}, 1));
			std::atomic<std::size_t> completed{0};
			CHECK(!convertDaaToIso(input.string(), output.string(), &completed));
			CHECK(completed.load() == 0 && !fs::exists(output));

			// The same decoder also handles compressed v1.10 index tables.
			auto index = makeDaaFixture(true, false, {}, 16384);
			index += stream;
			fixtureLE(index, 24, index.size(), 4);
			fixtureLE(index, 36, 0x104001, 4);
			fixtureLE(index, 48, index.size(), 8);
			fixtureLE(index, 57, stream.size(), 4);
			fixtureLE(index, 72, daaFixtureHeaderCrc(std::string_view(index).substr(0, 72)), 4);
			writeFile(input, index);
			CHECK(!convertDaaToIso(input.string(), output.string(), &completed));
			CHECK(completed.load() == 0 && !fs::exists(output));
		}
	}

	/**
	 * @brief Checks compressed v1.10 indexes with one- and two-byte encoded sizes.
	 */
	void checkCompressedDaaIndex(const fs::path& input, const fs::path& output) {
		const std::string chunk(16384, 'X');
		for (const std::size_t count : {1u, 128u}) {
			const std::vector<std::pair<std::string, unsigned>> chunks(count, {chunk, 1});
			const std::string expected(count * chunk.size(), 'X');
			auto fixture = makeDaaFixture(true, false, chunks, expected.size());
			// Encode the index as a final stored DEFLATE block, including a size
			// greater than 255 to exercise little-endian header decoding.
			const auto indexSize = count * 2;
			std::string block(5, '\0');
			block[0] = 1;
			fixtureLE(block, 1, indexSize, 2);
			fixtureLE(block, 3, 0xffffu - indexSize, 2);
			fixture.insert(76, block);
			fixtureLE(fixture, 24, 76 + block.size() + indexSize, 4);
			fixtureLE(fixture, 36, 0x104001, 4);
			fixtureLE(fixture, 57, block.size() + indexSize, 4);
			fixtureLE(fixture, 48, fixture.size(), 8);
			fixtureLE(fixture, 72, daaFixtureHeaderCrc(std::string_view(fixture).substr(0, 72)), 4);
			writeFile(input, fixture);
			std::atomic<std::size_t> completed{0};
			CHECK(convertDaaToIso(input.string(), output.string(), &completed));
			CHECK(readFile(output) == expected && completed.load() == expected.size());
			fs::remove(output);
		}
	}

	/**
	 * @brief Verifies that an oversized compressed index does not touch its unused pages.
	 */
	void checkCompressedDaaIndexMemory(const fs::path& input, const fs::path& output) {
		constexpr std::size_t dataOffset = 0xffff00;
		const std::string expected(16384, 'X');
		auto fixture = makeDaaFixture(true, false, {{expected, 1}}, expected.size());
		fixture.resize(78); // Retain only the header and two index bytes.
		fixture.insert(76, std::string("\x01\x02\x00\xfd\xff", 5));
		fixtureLE(fixture, 24, dataOffset, 4);
		fixtureLE(fixture, 36, 0x104001, 4);
		fixtureLE(fixture, 57, 7, 4);
		const auto before = peakResidentKiB();
		for (const bool valid : {false, true}) {
			fixtureLE(fixture, 48, dataOffset + (valid ? expected.size() : 0), 8);
			fixtureLE(fixture, 72, daaFixtureHeaderCrc(std::string_view(fixture).substr(0, 72)), 4);
			writeFile(input, fixture);
			// Use a sparse file so fixture construction cannot mask peak RSS growth.
			fs::resize_file(input, dataOffset);
			if (valid) {
				std::ofstream stream(input, std::ios::binary | std::ios::app);
				stream.write(expected.data(), expected.size());
				stream.close();
				CHECK(stream.good());
			}
			std::atomic<std::size_t> completed{0};
			CHECK(convertDaaToIso(input.string(), output.string(), &completed) == valid);
			if (valid) {
				CHECK(readFile(output) == expected && completed.load() == expected.size());
				fs::remove(output);
			} else {
				CHECK(completed.load() == 0 && !fs::exists(output));
			}
			const auto after = peakResidentKiB();
			if (before && after) {
				CHECK(*after <= *before + 12u * 1024);
			}
		}
	}

	/**
	 * @brief Exercise both header byte orders even on little-endian hosts.
	 */
	void checkDaaByteOrder() {
		daa_t header{};
		header.version = 0x12345678u;
		header.isosize = 0x0123456789abcdefULL;
		header.daasize = 0xfedcba9876543210ULL;

		swap_daa_if_be(&header, 0);
		CHECK(header.version == 0x12345678u);
		CHECK(header.isosize == 0x0123456789abcdefULL);

		swap_daa_if_be(&header, 1);
		CHECK(header.version == 0x78563412u);
		CHECK(header.isosize == 0xefcdab8967452301ULL);
		CHECK(header.daasize == 0x1032547698badcfeULL);
	}

	/**
	 * @brief Checks DAA v1.00/v1.10 and GBI decoding against independent known payloads.
	 */
	void checkDaaFixtures(const fs::path& input, const fs::path& output) {
		constexpr std::size_t chunkSize = 16384;
		const auto raw = repeatPayload(std::string_view("raw\0\xff", 5), chunkSize);
		const auto dynamic = repeatPayload(std::string_view("ISO regression payload\0\xff", 24), chunkSize);
		const auto lzma = repeatPayload(std::string_view("LZMA regression payload\0\xff", 25), chunkSize);
		const auto tail = repeatPayload(std::string_view("final-sector\0\xff", 14), 518);
		// A final stored DEFLATE block is five bytes larger than its decoded data.
		// DAA 1.00 must still inflate it rather than misclassify it as raw.
		std::string stored("\x01\x00\x40\xff\xbf", 5);
		stored += raw;
		// Independent vectors produced with Python zlib (raw DEFLATE) and lzma (raw LZMA1).
		const auto dynamicDeflate = fixtureHex(
			"edc8b10d80200000304fe11d26062e20911013230626aec72f9cdab131a7306a1b75ceab3fe12debeee53c76f4de7befbdf7de7befbdf7de7befbdf7de7befbdf7de7befbdf7de7befbdf7de7befbdf7de7beffd6fff01");
		const auto fixedDeflate = fixtureHex("4bcbcc4bccd12d4e4d2ec92f62f89f36ca1b913c00");
		const auto lzmaStream = fixtureHex(
			"00261685bc45f128cb99fc39e5a7deecbcdefa44ffee3d1fea411f2f85b7c86e26b0aac6f99d8c9ce81af49806b4a73503d950fe6b870ab0fc06dd452616a6f5176743b3575032289b847454b58567d978ffffc0c68000");
		const auto check = [&](bool modern, bool gbi,
		                       const std::vector<std::pair<std::string, unsigned>>& chunks,
		                       const std::string& expected) {
			const auto archive = gbi ? input.parent_path() / "image.gbi" : input;
			writeFile(archive, makeDaaFixture(modern, gbi, chunks, expected.size()));
			std::atomic<std::size_t> completed{0};
			CHECK(estimateConversionBatchBytes({archive.string()}, ImageFormat::Daa) == expected.size());
			CHECK(convertDaaToIso(archive.string(), output.string(), &completed));
			CHECK(readFile(output) == expected && completed.load() == expected.size());
		};
		check(false, false, {{stored, 1}, {dynamicDeflate, 1}, {fixedDeflate, 1}}, raw + dynamic + tail);
		checkDaaVolumes(input.parent_path(), output,
			makeDaaFixture(false, false, {{stored, 1}, {stored, 1}}, 2 * chunkSize), raw + raw);
		check(false, true, {{stored, 1}, {dynamicDeflate, 1}, {fixedDeflate, 1}}, raw + dynamic + tail);
		check(true, false, {{raw, 1}, {lzmaStream, 0}, {fixedDeflate, 1}}, raw + lzma + tail);
		// Exercise repeated ownership swaps and transitions in both directions.
		check(true, false, {{raw, 1}}, raw);
		check(true, false, {{raw, 1}, {dynamic, 1}, {lzmaStream, 0}, {raw, 1}},
			raw + dynamic + lzma + raw);
		check(true, false, {{dynamicDeflate, 1}, {raw, 1}, {dynamicDeflate, 1}, {raw, 1}},
			dynamic + raw + dynamic + raw.substr(0, 518));
		check(true, true, {{raw, 1}, {lzmaStream, 0}, {dynamic, 1}},
			raw + lzma + dynamic.substr(0, 518));
		check(true, false, {{raw + "pad!", 1}, {dynamicDeflate, 1}, {raw, 1}},
			raw + dynamic + raw);
		// The final decoded chunk may contain padding beyond the declared ISO size.
		check(true, false, {{raw, 1}, {raw, 1}}, raw + raw.substr(0, 517));
		fs::remove(output);
		std::atomic<std::size_t> completed{0};
		std::atomic<bool> observedCancelDaa{false};
		GlobalState::g_operationCancelled = true;
		const bool cancelled = convertDaaToIso(input.string(), output.string(), &completed, &observedCancelDaa);
		GlobalState::g_operationCancelled = false;
		CHECK(observedCancelDaa.load());
		CHECK(!cancelled && completed.load() == 0 && !fs::exists(output));
		CHECK(!convertDaaToIso(input.string() + ".missing", output.string(), nullptr));
		writeFile(input, std::string(76, '\0'));
		CHECK(estimateConversionBatchBytes({input.string()}, ImageFormat::Daa) == 0);
		CHECK(!convertDaaToIso(input.string(), output.string(), nullptr) && !fs::exists(output));

		// These errors occur after allocating the index table. ASan/LSan must
		// report no leaked index buffers, and a partial ISO must be removed.
		const auto checkFailure = [&](const std::string& fixture, std::size_t written) {
			writeFile(input, fixture);
			completed = 0;
			CHECK(!convertDaaToIso(input.string(), output.string(), &completed));
			CHECK(completed.load() == written && !fs::exists(output));
		};
		// Reserved DEFLATE block type, after a successfully decoded chunk.
		checkFailure(makeDaaFixture(false, false,
			{{stored, 1}, {std::string(1, '\x07'), 1}}, 2 * chunkSize), chunkSize);
		// Invalid LZMA stream with valid decoder properties.
		checkFailure(makeDaaFixture(true, false,
			{{raw, 1}, {std::string(5, '\xff'), 0}}, 2 * chunkSize), chunkSize);
		// Invalid LZMA properties fail before index allocation.
		checkFailure(makeDaaFixture(true, false, {{lzmaStream, 0}}, chunkSize, true), 0);
		// A truncated archive attempts to open a missing continuation volume.
		// Stream ownership must be released and partial output removed on failure.
		auto truncated = makeDaaFixture(false, false, {{stored, 1}, {stored, 1}}, 2 * chunkSize);
		truncated.pop_back();
		checkFailure(truncated, chunkSize);
		// A subsequent valid conversion must still succeed.
		check(true, false, {{raw, 1}, {lzmaStream, 0}}, raw + lzma);
	}
} // namespace isocmd_tests
