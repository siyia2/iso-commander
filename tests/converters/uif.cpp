// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"

import isocmd.backend.converters.api;
import isocmd.backend.infra.cancellation;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.converters.shared.sizeEstimation;

#include "fixtures.h"

namespace isocmd_tests {
	/**
	 * @brief Construct a UIF test image from the supplied blocks.
	 */
	std::string makeUifFixture(unsigned version, bool compressIndex) {
		const std::string raw(100, 'A');
		const auto compressed = version < 3 ? fixtureHex("789c73721a05a360148c8251300a46c14803008bcf101f") : fixtureHex("005d00008000ffffffffffffffff00216ffbbffea3b15ee5f83fb2a88296db9effff8a2a0000");
		std::string table(72, '\0');
		fixtureLE(table, 8, raw.size(), 4);
		fixtureLE(table, 16, 1, 4);
		fixtureLE(table, 20, 1, 4);
		fixtureLE(table, 36, 1, 4);
		fixtureLE(table, 40, 1, 4);
		fixtureLE(table, 44, 3, 4);
		fixtureLE(table, 48, raw.size(), 8);
		fixtureLE(table, 56, compressed.size(), 4);
		fixtureLE(table, 60, 2, 4);
		fixtureLE(table, 64, 1, 4);
		fixtureLE(table, 68, 5, 4);
		if (compressIndex) {
			table = version < 3 ? fixtureHex("789c636080801428cd08c5c80026c68ca44e1c8899a0e2ac400c00255000ef") : fixtureHex("005d00008000ffffffffffffffff00006a977ab16d8d921df00113487964e3fa1bf3456c6bf3a8ffff19900000");
		}
		std::string header(16, '\0');
		header.replace(0, 4, "blhr");
		fixtureLE(header, 4, table.size() + 8, 4);
		fixtureLE(header, 8, compressIndex, 4);
		fixtureLE(header, 12, 3, 4);
		std::string footer(64, '\0');
		footer.replace(0, 4, "bbis");
		fixtureLE(footer, 4, 64, 4);
		fixtureLE(footer, 8, version, 2);
		fixtureLE(footer, 10, 8, 2);
		fixtureLE(footer, 16, 3, 4);
		fixtureLE(footer, 20, 2048, 4);
		fixtureLE(footer, 24, 123, 4);
		fixtureLE(footer, 28, raw.size() + compressed.size(), 8);
		fixtureLE(footer, 36, header.size() + table.size() + footer.size(), 4);
		return raw + compressed + header + table + footer;
	}

	/**
	 * @brief Compare the converted UIF samples with their expected output.
	 */
	void checkUifFixtures(const fs::path& input, const fs::path& output) {
		const auto expected = std::string(100, 'A') + std::string(4096 - 100, '\0') + std::string(123, 'B');
		for (unsigned version : {0u, 1u, 2u, 3u, 4u, 65535u}) {
			for (bool compressedIndex : {false, true}) {
				writeFile(input, makeUifFixture(version, compressedIndex));
				std::atomic<std::size_t> completed{0};
				CHECK(estimateUifIsoBytes(input.string()) == expected.size());
				CHECK(estimateConversionBatchBytes({input.string()}, ImageFormat::Uif) == expected.size());
				CHECK(estimateConversionBatchBytes({input.string()}, ImageFormat::Ccd) == 0);
				CHECK(convertUifToIso(input.string(), output.string(), &completed));
				CHECK(readFile(output) == expected && completed.load() == expected.size());
				fs::remove(output);
			}
		}
	}

	/**
	 * @brief Check rejection and cleanup for unsupported or damaged UIF inputs.
	 */
	void checkUifFailures(const fs::path& input, const fs::path& output) {
		const auto valid = makeUifFixture(2, false);
		const auto fails = [&](const std::string& data) {
			writeFile(input, data);
			CHECK(!convertUifToIso(input.string(), output.string(), nullptr));
			CHECK(!fs::exists(output));
		};
		fails("short UIF");
		auto bad = valid;
		bad[bad.size() - 64 + 10] = 9; // non-ISO payload
		fails(bad);
		bad = valid;
		bad[bad.size() - 8] = 1; // encrypted
		fails(bad);
		bad = valid;
		bad[100] = 0; // invalid zlib framing after two completed blocks
		fails(bad);
		bad = valid;
		fixtureLE(bad, bad.size() - 64 - 72 + 60, 3, 4); // outside image
		fails(bad);
		bad = valid;
		bad[bad.size() - 7] = 2; // alternate encryption
		fails(bad);
		writeFile(input, valid);
		std::atomic<bool> cancelled{false};
		std::atomic<std::size_t> completed{0};
		GlobalState::g_operationCancelled = true;
		const bool result = convertUifToIso(input.string(), output.string(), &completed, &cancelled);
		GlobalState::g_operationCancelled = false;
		CHECK(!result && cancelled && completed == 0 && !fs::exists(output));
	}

	/**
	 * @brief Check the reconstructed offsets and sizes of UIF blocks.
	 */
	void checkUifLayout(const fs::path& input, const fs::path& output) {
		const auto valid = makeUifFixture(2, false);
		const auto table = valid.size() - 64 - 72;
		const auto check = [&](const std::string& data, const std::string& expected) {
			writeFile(input, data);
			std::atomic<std::size_t> completed{0};
			CHECK(estimateUifIsoBytes(input.string()) == expected.size());
			CHECK(convertUifToIso(input.string(), output.string(), &completed));
			CHECK(readFile(output) == expected && completed == expected.size());
			fs::remove(output);
		};
		auto data = valid;
		data[data.size() - 8] = static_cast<char>(0x80); // reserved key1
		check(data, std::string(100, 'A') + std::string(3996, '\0') + std::string(123, 'B'));
		// Write the last block at sector 1, overlapping the zero block.
		fixtureLE(data, table + 60, 1, 4);
		check(data, std::string(100, 'A') + std::string(1948, '\0') + std::string(2048, 'B'));
		// Reverse the overlapping writes: the last zero block wins.
		const auto second = data.substr(table + 24, 24);
		data.replace(table + 24, 24, data.substr(table + 48, 24));
		data.replace(table + 48, 24, second);
		check(data, std::string(100, 'A') + std::string(3996, '\0'));
		// Reverse all entries: both input and output positions must seek backwards.
		data = valid;
		data.replace(table, 24, valid.substr(table + 48, 24));
		data.replace(table + 48, 24, valid.substr(table, 24));
		check(data, std::string(100, 'A') + std::string(3996, '\0') + std::string(123, 'B'));
		// Move the zero block over the first sector, leaving a sparse middle sector.
		data = valid;
		fixtureLE(data, table + 36, 0, 4);
		check(data, std::string(4096, '\0') + std::string(123, 'B'));
	}

	/**
	 * Single-entry fixture with a separately generated compressed payload.
	 */
	/**
	 * @brief Build a single-block UIF image for decoder boundary tests.
	 */
	static std::string makeUifSingleBlock(const std::string& payload, unsigned version,
		unsigned count, unsigned type) {
		std::string index(40, '\0'), footer(64, '\0');
		index.replace(0, 4, "blhr");
		fixtureLE(index, 4, 32, 4);
		fixtureLE(index, 12, 1, 4);
		fixtureLE(index, 24, payload.size(), 4);
		fixtureLE(index, 32, count, 4);
		fixtureLE(index, 36, type, 4);
		footer.replace(0, 4, "bbis");
		fixtureLE(footer, 4, 64, 4);
		fixtureLE(footer, 8, version, 2);
		fixtureLE(footer, 10, 8, 2);
		fixtureLE(footer, 16, count, 4);
		fixtureLE(footer, 20, 2048, 4);
		fixtureLE(footer, 28, payload.size(), 8);
		fixtureLE(footer, 36, 104, 4);
		return payload + index + footer;
	}

	/**
	 * @brief Exercise the additional supported UIF block encodings.
	 */
	void checkUifExtended(const fs::path& input, const fs::path& output) {
		// Python/liblzma raw X86 + LZMA1 chain, independent of production decoder.
		const auto payload = fixtureHex("015d00008000ffffffffffffffff0074053c193e10516df9c09ac992053b4600de3c4005825bc2d12638c6732476bc141bf7fd02faef66175aaf7774f89b8ca1c71ffee810c50389c67155a900f3c92f3b61ca0de06e59bf067c17652c7b9f6a2127103d72d2c6f592f634d0ddc4186e3c95b3f42cb82a4636c6d3bfa3202cfb0ac67b725579d4b07a2758de8be6ef90c61b684b042e5347149c555d1ca5aab735ed64ccc94f69d7f6ad8aa31a1b15a12e57fa2ee691e379bfa6e3868f44339d2655fc1627faa948c62ccfc9480b9e0751ac9e710d7a32f3041411c5b52b04b13457c5a02d59bb4492ba68426f4313bd58148c6ab319bb8afaaf289ba1655e001399ff3b91e20eb32f419e8e1a6c0099fa2f57979cf667f419ed7cc32cf109660d9c7e99ae597838360c02424d00b793c799459722b4032c255257be70b94dc0cf3918753091f25a6b487fed734933ec992f582818f3e24cc55e60933493bc0051b7495a0214264535e90700cdfffbfb2440");
		std::string expected;
		for (unsigned i = 0; i < 128; ++i) {
			expected += fixtureHex("e810000000e9f0ffffff909090909090");
		}
		writeFile(input, makeUifSingleBlock(payload, 3, 1, 5));
		CHECK(convertUifToIso(input.string(), output.string(), nullptr));
		CHECK(readFile(output) == expected);
		fs::remove(output);
		constexpr unsigned count = 32769;
		writeFile(input, makeUifSingleBlock({}, 2, count, 3));
		std::atomic<std::size_t> completed{0};
		CHECK(estimateUifIsoBytes(input.string()) == std::size_t(count) * 2048);
		CHECK(convertUifToIso(input.string(), output.string(), &completed));
		CHECK(fs::file_size(output) == std::size_t(count) * 2048 && completed == fs::file_size(output));
		std::ifstream stream(output, std::ios::binary);
		CHECK(stream.get() == 0);
		stream.seekg(-1, std::ios::end);
		CHECK(stream.get() == 0);
		stream.close();
		fs::remove(output);
	}

	/** @brief Check independent LZMA streams and Adler-32 reduction across several batches. */
	void checkUifReuse(const fs::path& input, const fs::path& output) {
		auto image = makeUifFixture(3, false);
		const auto table = image.size() - 64 - 72;
		// Replace the zero block with a second reference to the final LZMA stream.
		image.replace(table + 24, 24, image.substr(table + 48, 24));
		fixtureLE(image, table + 36, 1, 4);
		writeFile(input, image);
		CHECK(convertUifToIso(input.string(), output.string(), nullptr));
		CHECK(readFile(output) == std::string(100, 'A') + std::string(1948, '\0') + std::string(2171, 'B'));
		fs::remove(output);

		// Python zlib.compress(b'\xff' * 16384).
		auto compressed = fixtureHex("789cedc13101000000c2a0fea9670c1fa000000000000000000000000000000080b701b0d9c3b2");
		writeFile(input, makeUifSingleBlock(compressed, 2, 8, 5));
		CHECK(convertUifToIso(input.string(), output.string(), nullptr));
		CHECK(readFile(output) == std::string(16384, static_cast<char>(0xff)));
		fs::remove(output);
		compressed.back() ^= 1;
		writeFile(input, makeUifSingleBlock(compressed, 2, 8, 5));
		CHECK(!convertUifToIso(input.string(), output.string(), nullptr));
		CHECK(!fs::exists(output));
	}
} // namespace isocmd_tests
