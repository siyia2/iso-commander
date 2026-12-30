// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"

import isocmd.backend.converters.api;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.converters.shared.sizeEstimation;

#include "fixtures.h"

namespace isocmd_tests {
	/**
	 * @brief Generates NRG metadata independently from the production parser.
	 */
	static void nrgFixtureBe(std::string& bytes, std::uint64_t value, unsigned width) {
		while (width) {
			bytes.push_back(static_cast<char>(value >> (8 * --width)));
		}
	}

	/**
	 * @brief Build an NRG metadata chunk with a length-prefixed payload.
	 */
	static std::string nrgFixtureChunk(std::string_view id, const std::string& data) {
		std::string chunk(id);
		nrgFixtureBe(chunk, data.size(), 4);
		return chunk + data;
	}

	/**
	 * @brief Construct an NRG test image with controlled track metadata.
	 */
	std::string makeNrgFixture(const std::string& payload, std::size_t offset, bool wide, bool dao) {
		const unsigned width = wide ? 8 : 4;
		std::string fixture(offset, '\0');
		fixture += payload;
		const auto metadata = fixture.size();
		std::string track;
		if (dao) {
			track.resize(22 + 18, '\0');
			track[20] = track[21] = 1;
			track[22 + 12] = 8; // big-endian sector size 2048
			nrgFixtureBe(track, 0, width);
			nrgFixtureBe(track, offset, width);
			nrgFixtureBe(track, metadata, width);
			fixture += nrgFixtureChunk(wide ? "CUEX" : "CUES", std::string(32, '\0'));
			fixture += nrgFixtureChunk(wide ? "DAOX" : "DAOI", track);
		} else {
			nrgFixtureBe(track, offset, width);
			nrgFixtureBe(track, payload.size(), width);
			track.resize(wide ? 32 : 20, '\0');
			fixture += nrgFixtureChunk(wide ? "ETN2" : "ETNF", track);
		}
		fixture += nrgFixtureChunk("SINF", std::string("\0\0\0\1", 4));
		fixture += nrgFixtureChunk("MTYP", std::string("\0\0\0\1", 4));
		fixture += nrgFixtureChunk("END!", {});
		fixture += wide ? "NER5" : "NERO";
		nrgFixtureBe(fixture, metadata, width);
		return fixture;
	}

	/**
	 * @brief Compare the extracted NRG payload with the expected track bytes.
	 */
	void checkNrgMetadata(const fs::path& input, const fs::path& output) {
		const auto payload = repeatPayload(std::string_view("NRG\0\xff", 5), 2048 * 513);
		for (bool wide : {false, true}) {
			for (bool dao : {false, true}) {
				for (std::size_t offset : {0, 4096, 307200}) {
					const auto fixture = makeNrgFixture(payload, offset, wide, dao);
					if (wide && dao) {
						CHECK(fixture.size() == offset + payload.size() + 156);
					}
					writeFile(input, fixture);
					std::atomic<std::size_t> completed{0};
					CHECK(estimateConversionBatchBytes({input.string()}, ImageFormat::Nrg) == payload.size());
					CHECK(convertNrgToIso(input.string(), output.string(), &completed));
					CHECK(readFile(output) == payload && completed.load() == payload.size());
				}
			}
		}
		// Older TINF records and the short ETN2 variant carry the same data range.
		for (const std::string_view id : {"TINF", "ETN2"}) {
			const unsigned width = id == "ETN2" ? 8 : 4;
			std::string track;
			nrgFixtureBe(track, 0, width);
			nrgFixtureBe(track, payload.size(), width);
			nrgFixtureBe(track, 2, 4); // cooked Mode 2 Form 1
			track.resize(width == 8 ? 28 : 12, '\0');
			std::string fixture = payload + nrgFixtureChunk(id, track) + nrgFixtureChunk("END!", {});
			fixture += width == 8 ? "NER5" : "NERO";
			nrgFixtureBe(fixture, payload.size(), width);
			writeFile(input, fixture);
			CHECK(estimateNrgIsoBytes(input.string()) == payload.size());
			CHECK(convertNrgToIso(input.string(), output.string(), nullptr));
			CHECK(readFile(output) == payload);
		}
		fs::remove(output);
	}

	/**
	 * @brief Exercises a 64-bit footer and track offset without allocating a large fixture.
	 */
	void checkNrgLargeOffset(const fs::path& input, const fs::path& output) {
		const std::uint64_t offset = (std::uint64_t{1} << 32) + 4096;
		const std::string payload(2048 * 2, '\x5a');
		std::string track;
		nrgFixtureBe(track, offset, 8);
		nrgFixtureBe(track, payload.size(), 8);
		track.resize(32, '\0');
		std::string metadata = nrgFixtureChunk("ETN2", track) + nrgFixtureChunk("END!", {}) + "NER5";
		// Include padding between the track end and metadata, not part of the ISO.
		const std::string padding(2048, '\xa5');
		nrgFixtureBe(metadata, offset + payload.size() + padding.size(), 8);
		std::ofstream out(input, std::ios::binary | std::ios::trunc);
		out.seekp(static_cast<std::streamoff>(offset));
		out << payload << padding << metadata;
		out.close();
		CHECK(out.good());
		CHECK(estimateNrgIsoBytes(input.string()) == payload.size());
		std::atomic<std::size_t> completed{0};
		CHECK(convertNrgToIso(input.string(), output.string(), &completed));
		CHECK(readFile(output) == payload && completed.load() == payload.size());
		fs::remove(output);
		fs::remove(input);
	}

	/**
	 * @brief Verify rejection of malformed NRG metadata and track boundaries.
	 */
	void checkNrgMalformed(const fs::path& input, const fs::path& output) {
		const std::string payload(2048 * 20, '\x5a');
		const auto valid = makeNrgFixture(payload, 0, true, false);
		const auto reject = [&](std::string fixture) {
			writeFile(input, fixture);
			std::atomic<std::size_t> completed{0};
			CHECK(estimateNrgIsoBytes(input.string()) == 0);
			CHECK(!convertNrgToIso(input.string(), output.string(), &completed));
			CHECK(completed.load() == 0 && !fs::exists(output));
		};
		auto bad = valid;
		// ETN2 offset plus length must not wrap into an apparently valid range.
		bad.replace(payload.size() + 8, 8, 8, '\xff');
		reject(bad);
		bad = valid;
		bad.replace(payload.size() + 16, 8, 8, '\xff');
		reject(bad);
		bad = valid;
		bad.replace(bad.size() - 8, 8, 8, '\xff');
		reject(bad);
		bad = valid;
		bad.back() = '\xff'; // metadata offset outside the chunk chain
		reject(bad);
		bad = valid;
		bad[payload.size() + 4] = '\x7f'; // oversized metadata chunk
		reject(bad);
		bad = valid;
		bad[payload.size() + 8 + 7] = 1; // data range crosses into metadata
		reject(bad);
		bad = valid;
		bad[payload.size() + 8 + 19] = 7; // audio track
		reject(bad);
		bad = valid;
		bad.replace(bad.size() - 20, 4, "JUNK"); // missing END! chunk
		reject(bad);
		reject(valid.substr(0, valid.size() - 4));
		reject(std::string(307201, '\0')); // no footer or legacy ISO signature
	}
} // namespace isocmd_tests
