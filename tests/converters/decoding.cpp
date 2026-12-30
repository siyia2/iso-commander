// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file decoding.cpp
 * @brief Direct regression tests for shared image decoders.
 */

#include "../common/testHarness.h"

import isocmd.backend.converters.decoding.decompression;
import isocmd.backend.converters.decoding.legacySector;

#include "fixtures.h"

namespace isocmd_tests {
	namespace {
		using namespace isocmd_decompression;
		using namespace isocmd_legacy_sector;
		using Bytes = std::vector<std::uint8_t>;

		/** @brief Convert a hexadecimal fixture to an owned decoder buffer. */
		Bytes bytes(std::string_view hex) {
			const auto data = fixtureHex(hex);
			return Bytes(data.begin(), data.end());
		}

		/** @brief Reject malformed raw blocks without exceeding the caller's capacity. */
		void deflateBounds() {
			TinfTables tables{};
			tinf_init(tables);
			constexpr unsigned types[] = {0, 1, 2};
			const auto reject = [&](std::string_view hex, std::size_t capacity) {
				const auto input = bytes(hex);
				Bytes output(capacity + 8, 0xa5);
				auto size = capacity;
				CHECK(tinf_uncompress(tables, output.data(), &size, input.data(), input.size(), types) != TINF_OK);
				CHECK(size <= capacity);
				CHECK(std::all_of(output.begin() + capacity, output.end(), [](auto b) { return b == 0xa5; }));
			};
			// Missing header, reserved block type, short LEN, invalid NLEN and short payload.
			for (auto hex : {"", "05", "07", "010100", "010100000041", "010200fdff41"}) {
				reject(hex, 8);
			}
			reject("010100feff41", 0);
			reject("730400", 0);
			// A dynamic tree without an end-of-block symbol and an incomplete code tree.
			reject("050024e9ff6d", 32);
			reject("050000e4ffff", 32);
			// Reserved fixed length and distance codes, then dynamic repeat overruns.
			for (auto hex : {"1b0300", "033e00", "037a00", "050024e9ff6b01", "050024e9ffeb00"}) {
				reject(hex, 32);
			}
			// A stored block followed by a fixed block must share the output cursor.
			const auto mixed = bytes("000100feff42730400");
			Bytes output(2);
			auto size = output.size();
			CHECK(tinf_uncompress(tables, output.data(), &size, mixed.data(), mixed.size(), types) == TINF_OK);
			CHECK(size == 2 && output == bytes("4241"));
		}

		/** @brief Cross the nine-bit lookup boundary and a byte-aligned stored block. */
		void deflatePrefixes() {
			TinfTables tables{};
			tinf_init(tables);
			constexpr unsigned types[] = {0, 1, 2};
			const std::pair<std::string_view, Bytes> fixtures[] = {
				// Dynamic codes of lengths 1 through 10, including a ten-bit end marker.
				{"05c0018224390cc3b0b78172aa67efff0f3a68f7bedfdfbffffe07", bytes("4142434445464748494a")},
				// zlib Z_FIXED with Z_SYNC_FLUSH between ABCD and EFG.
				{"7274727601000000ffff7375730700", bytes("41424344454647")},
				// Seven-bit end marker with fewer than nine input bits available.
				{"9b3071d2e4295301", bytes("909192939495")}, {"0300", {}}
			};
			for (const auto& [hex, expected] : fixtures) {
				const auto input = bytes(hex);
				Bytes output(expected.size() + 1, 0xa5);
				for (std::size_t n = 0; n <= input.size(); ++n) {
					auto size = expected.size();
					const int result = tinf_uncompress(tables, output.data(), &size, input.data(), n, types);
					CHECK((result == TINF_OK) == (n == input.size()));
					CHECK(size <= expected.size() && output.back() == 0xa5);
					if (result == TINF_OK) {
						CHECK(size == expected.size() && std::equal(expected.begin(), expected.end(), output.begin()));
					}
				}
			}
		}

		/** @brief Cover distance-one, overlapping and disjoint fixed DEFLATE matches. */
		void deflateMatches() {
			TinfTables tables{};
			tinf_init(tables);
			constexpr unsigned types[] = {0, 1, 2};
			const std::pair<std::string_view, std::string_view> fixtures[] = {
				{"73040200", "AAAA"}, {"7374024200", "ABABA"},
				{"737472062200", "ABCABC"}, {"73747276016200", "ABCDABC"}
			};
			for (const auto& [hex, expected] : fixtures) {
				const auto input = bytes(hex);
				Bytes output(expected.size() + 8, 0xa5);
				auto size = expected.size();
				CHECK(tinf_uncompress(tables, output.data(), &size, input.data(), input.size(), types) == TINF_OK);
				CHECK(size == expected.size() && std::equal(expected.begin(), expected.end(), output.begin()));
				CHECK(std::all_of(output.begin() + size, output.end(), [](auto b) { return b == 0xa5; }));
				std::fill(output.begin(), output.end(), 0xa5);
				size = expected.size() - 1;
				CHECK(tinf_uncompress(tables, output.data(), &size, input.data(), input.size(), types) != TINF_OK);
				CHECK(std::all_of(output.begin() + expected.size() - 1, output.end(), [](auto b) { return b == 0xa5; }));
			}
		}

		/** @brief Exercise zlib framing, exact output length and independent zlib vectors. */
		void zlibFrames() {
			Bytes output(1);
			for (auto hex : {"789c", "779c030000000001", "889c030000000001", "789d030000000001",
				"7820030000000001", "789c0700000001", "789c030000000001", "789c73040000420043"}) {
				CHECK(!decodeZlib(bytes(hex), output));
			}
			CHECK(decodeZlib(bytes("789c73040000420042"), output) && output[0] == 'A');
			const auto dynamic = bytes("789cedc9450100200004b0acb8bb939e20dcbe239471219536d6f910532eb5f531d73e976030180c0683f9741e2ac179de");
			const auto expected = repeatPayload("abcdefghijklmnopqrstuvwxyz", 2080);
			output.resize(expected.size());
			CHECK(decodeZlib(dynamic, output));
			CHECK(std::equal(output.begin(), output.end(), expected.begin()));
			output.pop_back();
			CHECK(!decodeZlib(dynamic, output));
		}

		/** @brief Reset probability state after rejected and truncated raw LZMA streams. */
		void lzmaStreams() {
			CLzmaDec decoder{};
			LzmaDec_Construct(&decoder);
			auto props = bytes("5d00000000");
			Bytes output(64, 0xa5);
			const auto input = bytes("00309888983bf8bbf15502e45b5b9606d14acd228145dccad237d9b3348129ffffec120000");
			CHECK(!lzma_decode_full(&decoder, input.data(), input.size(), output.data(), output.size()));
			CHECK(LzmaDec_Allocate(&decoder, props.data(), 4) != SZ_OK);
			CHECK(LzmaDec_Allocate(&decoder, props.data(), 5) == SZ_OK);
			CHECK(decoder.dicSize == 4096);
			const auto decode = [&](std::span<const std::uint8_t> stream, std::size_t capacity) {
				LzmaDec_Init(&decoder);
				std::fill(output.begin(), output.end(), 0xa5);
				const auto size = lzma_decode_full(&decoder, stream.data(), stream.size(), output.data(), capacity);
				CHECK(std::all_of(output.begin() + capacity, output.end(), [](auto b) { return b == 0xa5; }));
				return size;
			};
			constexpr std::string_view expected = "abcd1234abcdABC1234XYZabcd1234XYZ1234abcXYZabc1234XYZabcd1234";
			for (std::size_t n = 0; n < input.size(); ++n) {
				CHECK(decode(std::span(input).first(n), output.size()) == 0);
			}
			for (std::size_t n = 0; n < expected.size(); ++n) {
				CHECK(decode(input, n) == 0);
			}
			CHECK(!decode(bytes("0100000000"), 1));
			// A match or repetition cannot precede the first literal.
			CHECK(!decode(bytes("0080000000000000"), 8));
			CHECK(!decode(bytes("00c0000000000000"), 8));
			// One literal with a flushed range coder and no end marker.
			CHECK(decode(bytes("00207ffc0000"), 1) == 1 && output[0] == 'A');
			CHECK(decode(input, expected.size()) == expected.size());
			CHECK(std::equal(expected.begin(), expected.end(), output.begin()));

			// Independently encoded with liblzma. Select the fourth saved match distance.
			const auto rep = bytes("003199086c794e4acd7fdf89732498e1e474786d03fa5207e7413903273e9a2de0800b67fffff7481000");
			constexpr std::string_view text = "cdbcbadaddcabbabcbaacabaccdcddcabadbdaaabb";
			CHECK(decode(rep, text.size()) == text.size());
			CHECK(std::equal(text.begin(), text.end(), output.begin()));
			// Independent liblzma stream with distinct literals spanning the full byte range.
			const auto literals = bytes("002d8818aaa3949f561852d2f88773905e338c30ee4b3b496d43dbff84692f50"
				"83d4448f35cb5aa89534b9ed91a76a9977c950fb2dc88effffe0020000");
			CHECK(decode(literals, 48) == 48);
			for (unsigned i = 0; i < 48; ++i) {
				CHECK(output[i] == static_cast<std::uint8_t>(i * 197 + 91));
			}
			props[0] = 0;
			CHECK(LzmaDec_Allocate(&decoder, props.data(), 5) == SZ_OK);
			CHECK(decoder.lc == 0 && decoder.lp == 0 && decoder.pb == 0);
		}

		/** @brief Reset the cursor and context masks across independent liblzma vectors. */
		void lzmaContexts() {
			const auto pattern = repeatPayload("abcd1234", 128) + repeatPayload("abce1234", 128)
				+ std::string(40, 'Z') + fixtureHex("000102030405060708090a0b0c0d0e0f1011121314151617");
			const auto expected = repeatPayload(pattern, 960);
			const std::pair<unsigned, Bytes> streams[] = {
				// lc=0, lp=4, pb=4 and lc=2, lp=2, pb=1 use the same probability allocation.
				{216, bytes("00309888664188c86634b691665dda8b5d8307d0222219910aa663ba31b5804a8e"
					"29bdc1d523be1ded016c0ceadb14b5c6a3f5a264b662ee56a80a9d3bfffddc02e9")},
				{65, bytes("00309888c9a74b742ddef4c6969a10e4da4af8842abf02083f10b13cd50d3148"
					"ad793338f09a835a78068d7a5d0a748f27a389fb53d65592a86e9dffffedfc27aa")}
			};
			CLzmaDec decoder{};
			auto props = bytes("0000100000");
			for (const auto& [context, input] : streams) {
				props[0] = static_cast<std::uint8_t>(context);
				CHECK(LzmaDec_Allocate(&decoder, props.data(), 5) == SZ_OK);
				Bytes output(expected.size());
				LzmaDec_Init(&decoder);
				CHECK(!lzma_decode_full(&decoder, input.data(), input.size() / 2, output.data(), output.size()));
				LzmaDec_Init(&decoder);
				CHECK(lzma_decode_full(&decoder, input.data(), input.size(), output.data(), output.size()) == expected.size());
				CHECK(std::equal(output.begin(), output.end(), expected.begin()));
			}
		}

		/** @brief Compare overlapping CALL and JMP candidates with liblzma's x86 filter. */
		void branchFilter() {
			const auto check = [](std::string_view encoded, std::string_view expected) {
				auto data = bytes(encoded);
				decodeX86Bcj(data);
				CHECK(data == bytes(expected));
			};
			check("e8010203", "e8010203");
			check("e800000000e9ffffffff", "e8fbffffffe9f5ffffff");
			check("e8e900001100", "e8e9faff1000");
			check("e8e800000100", "e8e8fffffe00");
			check("e8e8e8e811110000", "e8e8e8e811110000");
			check("e800e8110100ff", "e800e80a0100ff");
		}

		/** @brief Reject missing, truncated and inconsistent sector descriptors. */
		void sectorDescriptors(const fs::path& path) {
			const LegacySectorLayout layout{0, 18, legacyPayload, 0};
			std::string data(16 * legacyPayload, 0);
			data.append("\0CD001\1", 7);
			const auto reject = [&] {
				writeFile(path, data);
				std::ifstream input(path, std::ios::binary);
				CHECK(input && !legacyVolumeSectors(input, layout, false));
			};
			reject();
			data.resize(18 * legacyPayload);
			reject();
			data.replace(17 * legacyPayload, 7, "\2CD001\1", 7);
			reject();
			std::ifstream input(path, std::ios::binary);
			CHECK(!legacyMatches(input, 0, "signature-too-long"));
			CHECK(!legacyLayout(input, 1, 0, legacyPayload, 2));
		}

		/** @brief Verify logical block conversion and both-endian descriptor validation. */
		void volumeBounds() {
			std::array<unsigned char, 132> descriptor{};
			const auto set = [&](unsigned blocks, unsigned size) {
				descriptor[80] = descriptor[87] = blocks;
				descriptor[129] = descriptor[130] = size >> 8;
			};
			for (unsigned size : {512, 1024, 2048}) {
				set(16 * legacyPayload / size + 1, size);
				CHECK(legacyPrimaryVolumeSectors(descriptor, 16, 17) == 17);
			}
			set(16, 2048);
			CHECK(!legacyPrimaryVolumeSectors(descriptor, 16, 17));
			set(17, 4096);
			CHECK(!legacyPrimaryVolumeSectors(descriptor, 16, 34));
			set(17, 2048);
			descriptor[130] = 4;
			CHECK(!legacyPrimaryVolumeSectors(descriptor, 16, 17));
		}

		/** @brief Check failed opens, alias rejection and short transfers in temporary files. */
		void sectorTransfers(const fs::path& dir) {
			const auto source = (dir / "track").string();
			const auto destination = (dir / "out").string();
			const auto detect = +[](std::ifstream&) -> std::optional<LegacySectorLayout> {
				return LegacySectorLayout{0, 2, legacyPayload, 0};
			};
			CHECK(!legacyEstimate(source, detect));
			std::ifstream missing(source, std::ios::binary);
			CHECK(legacyLength(missing) == 0);
			CHECK(!legacyConvert(source, destination, detect, nullptr, nullptr));
			const std::string sector(legacyPayload, 'x');
			writeFile(source, sector);
			CHECK(!legacyConvert(source, source, detect, nullptr, nullptr));
			CHECK(readFile(source) == sector);
			CHECK(!legacyConvert(source, dir.string(), detect, nullptr, nullptr));
			std::atomic<std::size_t> completed{0};
			CHECK(!legacyConvert(source, destination, detect, &completed, nullptr));
			CHECK(completed.load() == legacyPayload && !fs::exists(destination));
			std::ifstream input(source, std::ios::binary);
			std::ofstream closed;
			std::array<char, legacyPayload> buffer{};
			const auto layout = *detect(input);
			CHECK(!legacyCopy(input, closed, layout, {}, buffer.data(), nullptr, nullptr));
			CHECK(!legacyCopy(input, closed, layout, buffer, buffer.data(), nullptr, nullptr));
			CHECK(closed.fail());
		}
	} // namespace

	/** @brief Run the shared decoder checks without external tools or image files. */
	void decoderBranches() {
		deflateBounds();
		deflatePrefixes();
		deflateMatches();
		zlibFrames();
		lzmaStreams();
		lzmaContexts();
		branchFilter();
		TempDir tmp;
		sectorDescriptors(tmp.path / "descriptors");
		volumeBounds();
		sectorTransfers(tmp.path);
	}
} // namespace isocmd_tests
