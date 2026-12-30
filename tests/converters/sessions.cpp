// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"

import isocmd.backend.converters.api;
import isocmd.backend.converters.daa2iso;
import isocmd.backend.converters.mdf2iso;
import isocmd.backend.infra.cancellation;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.converters.shared.sizeEstimation;

#include "fixtures.h"

namespace isocmd_tests {
	/** @brief Small ISO 9660 records with both byte orders and absolute file addresses. */
	static std::string sessionRecord(unsigned extent, unsigned bytes, std::string_view name) {
		std::string record(33 + (name.size() | 1), '\0');
		record[0] = static_cast<char>(record.size());
		record[2] = record[9] = static_cast<char>(extent);
		record[10] = record[17] = static_cast<char>(bytes & 255);
		record[11] = record[16] = static_cast<char>(bytes >> 8);
		record[25] = name.size() == 1 ? 2 : 0;
		record[28] = record[31] = 1;
		record[32] = static_cast<char>(name.size());
		record.replace(33, name.size(), name);
		return record;
	}

	/** @brief The appended root references one old file and one new file. */
	static std::string dataSession(unsigned start) {
		std::string track(24 * 2048, '\0');
		const auto root = sessionRecord(start + 20, 2048, std::string_view("\0", 1));
		auto directory = root + sessionRecord(start + 20, 2048, "\1") + sessionRecord(21, 3, "OLD.TXT;1");
		if (start) {
			directory += sessionRecord(start + 21, 3, "NEW.TXT;1");
		}
		const auto pvd = 16 * 2048;
		track.replace(pvd, 7, "\1CD001\1");
		track[pvd + 80] = track[pvd + 87] = 24;
		track[pvd + 120] = track[pvd + 123] = track[pvd + 124] = track[pvd + 127] = 1;
		track[pvd + 129] = track[pvd + 130] = 8;
		track[pvd + 132] = track[pvd + 139] = 10;
		track[pvd + 140] = static_cast<char>(start + 18);
		track[pvd + 151] = static_cast<char>(start + 19);
		track[18 * 2048] = track[19 * 2048] = 1;
		track[18 * 2048 + 2] = track[19 * 2048 + 5] = static_cast<char>(start + 20);
		track[18 * 2048 + 6] = track[19 * 2048 + 7] = 1;
		track.replace(pvd + 156, root.size(), root);
		track[pvd + 881] = 1;
		track.replace(17 * 2048, 7, "\xff" "CD001\1");
		track.replace(20 * 2048, directory.size(), directory);
		track.replace(21 * 2048, 3, start ? "new" : "old");
		return track;
	}

	/** @brief Two TAO sessions separated by an unstored gap. */
	static std::string sessionNrg(bool wide) {
		const auto first = dataSession(0);
		std::string image = first + dataSession(64);
		const auto width = wide ? 8u : 4u;
		const auto be = [&](std::uint64_t n, unsigned count) {
			while (count) {
				image.push_back(static_cast<char>(n >> (8 * --count)));
			}
		};
		for (unsigned i : {0u, 1u}) {
			image += wide ? "ETN2" : "ETNF";
			be(wide ? 32 : 20, 4);
			be(i * first.size(), width);
			be(first.size(), width);
			be(0, 4);
			be(64 * i, 4);
			be(0, width);
			image.append("SINF\0\0\0\4\0\0\0\1", 12);
		}
		image.append("END!\0\0\0\0", 8);
		image += wide ? "NER5" : "NERO";
		be(2 * first.size(), width);
		return image;
	}

	/** @brief Construct a CDI 3.5 table with a filename and per-track pregaps. */
	static std::string sessionCdi(bool raw) {
		std::string table(1, '\2'), image;
		for (unsigned i : {0u, 1u}) {
			const auto payload = dataSession(64 * i);
			const auto stride = raw ? 2352u : 2048u;
			image.append(150 * stride, '\0');
			for (unsigned j = 0; j < 24; ++j) {
				const auto pos = image.size();
				image.resize(pos + stride);
				if (raw) {
					image.replace(pos, 12, mdfSync);
					image[pos + 15] = 1;
				}
				image.replace(pos + (raw ? 16 : 0), 2048, payload, j * 2048, 2048);
			}
			std::string header(15, '\0');
			header[1] = 1;
			std::string track(0xe4 + 8 + 1, '\0');
			track[0] = track[1] = '\xff';
			track[16] = 1;
			track[17] = 'x';
			track[0x31] = 2;
			fixtureLE(track, 0x33, 150, 4);
			fixtureLE(track, 0x37, 24, 4);
			track[0x38 + 9] = 1;
			fixtureLE(track, 0x40 + 9, i, 4);
			fixtureLE(track, 0x44 + 9, i, 4);
			fixtureLE(track, 0x48 + 9, i * 64, 4);
			fixtureLE(track, 0x4c + 9, 174, 4);
			fixtureLE(track, 0x60 + 9, raw ? 2 : 0, 4);
			fixtureLE(track, 0x69 + 9, 174, 4);
			table += header + track;
		}
		table.append(15 + 0x5f + 4, '\0');
		fixtureLE(table, table.size() - 8, 0x80000006, 4);
		fixtureLE(table, table.size() - 4, table.size(), 4);
		return image + table;
	}

	/** @brief Wrap absolute-address sessions in the raw sector layouts used by the backends. */
	static std::string sessionRaw(const std::string& data, std::string_view ext) {
		const auto skip = ext == "b5i" ? 150u : 0u;
		const auto stride = ext == "mdf" ? 2448u : 2352u;
		const bool mode2 = ext == "img";
		std::string raw((data.size() / 2048 + skip) * stride, '\0');
		for (std::size_t i = 0; i < raw.size() / stride; ++i) {
			const auto pos = i * stride;
			raw.replace(pos, 12, mdfSync);
			raw[pos + 15] = mode2 ? 2 : 1;
			if (i >= skip) {
				raw.replace(pos + (mode2 ? 24 : 16), 2048, data, (i - skip) * 2048, 2048);
			}
		}
		if (ext == "mdf") {
			raw.replace(2352, 12, mdfDataSync);
		} else if (ext == "b5i" || ext == "bwi") {
			raw[2336 + 11] = static_cast<char>(0x90);
			raw[2336 + 13] = ext == "b5i" ? 0x48 : static_cast<char>(0xc1);
			raw[2336 + 15] = ext == "b5i" ? static_cast<char>(0xd8) : 0x12;
			raw[2352 + 13] = ext == "b5i" ? 0 : 2;
			raw[2352 + 14] = 1;
		}
		return raw;
	}

	/** @brief Verify each converter on the same logical disc, including compressed containers. */
	static void checkFlatSessions(const fs::path& dir, const fs::path& output, const std::string& expected) {
		auto data = dataSession(0) + std::string(40 * 2048, '\0') + dataSession(64);
		const auto check = [&](std::string ext, const std::string& image, auto convert, const std::string& wanted) {
			const auto path = (dir / ("flat." + ext)).string();
			writeFile(path, image);
			std::atomic<std::size_t> completed{0};
			CHECK(estimateConversionBatchBytes({path}, conversionFormat(ext).value()) == wanted.size());
			CHECK(convert(path, output.string(), &completed, nullptr));
			CHECK(completed.load() == wanted.size() && readFile(output) == wanted);
			fs::remove(output);
		};
		for (const auto ext : {"bin", "img"}) {
			check(ext, sessionRaw(data, ext), convertCcdToIso, expected);
		}
		check("mdf", sessionRaw(data, "mdf"), convertMdfToIso, expected);
		for (const auto ext : {"b5i", "bwi"}) {
			check(ext, sessionRaw(data, ext), convertB5iToIso, expected);
		}
		std::string header(304, '\0');
		header.replace(0, 16, "TTAFMPVOBCDIMG\1\0", 16);
		check("pdi", header + data, convertPdiToIso, expected);
		check("uif", makeUifSingleBlock(data, 2, static_cast<unsigned>(data.size() / 2048), 1), convertUifToIso, expected);
		std::vector<std::pair<std::string, unsigned>> chunks;
		for (std::size_t pos = 0; pos < data.size(); pos += 16384) {
			chunks.emplace_back(data.substr(pos, 16384), 1);
		}
		for (bool gbi : {false, true}) {
			check(gbi ? "gbi" : "daa", makeDaaFixture(true, gbi, chunks, data.size()), convertDaaToIso, expected);
		}
		// Three consecutive sessions with an absolute volume size in the final descriptor.
		auto third = dataSession(128);
		third[16 * 2048 + 80] = third[16 * 2048 + 87] = static_cast<char>(152);
		const auto three = data + std::string(40 * 2048, '\0') + third;
		auto latest = three;
		latest.replace(16 * 2048, 2048, third, 16 * 2048, 2048);
		check("pdi", header + three, convertPdiToIso, latest);
		// If the first volume includes the second descriptor, it belongs to file data.
		data[16 * 2048 + 80] = data[16 * 2048 + 87] = 88;
		check("pdi", header + data, convertPdiToIso, data);
		// A later descriptor with inconsistent byte orders cannot be published.
		data[16 * 2048 + 80] = data[16 * 2048 + 87] = 24;
		data[80 * 2048 + 87] = 25;
		const auto bad = (dir / "bad.pdi").string();
		writeFile(bad, header + data);
		CHECK(!convertPdiToIso(bad, output.string(), nullptr) && !fs::exists(output));
	}

	/** @brief Verify logical gap accounting, session selection and malformed table rejection. */
	void checkSessions(const fs::path& dir, const fs::path& output) {
		const auto last = dataSession(64);
		auto expected = dataSession(0) + std::string(40 * 2048, '\0') + last;
		expected.replace(16 * 2048, 2048, last, 16 * 2048, 2048);
		expected[16 * 2048 + 80] = expected[16 * 2048 + 87] = 88;
		checkFlatSessions(dir, output, expected);
		for (bool cdi : {false, true}) {
			const auto path = (dir / (cdi ? "sessions.cdi" : "sessions.nrg")).string();
			const auto estimate = cdi ? estimateCdiIsoBytes : estimateNrgIsoBytes;
			const auto convert = cdi ? convertCdiToIso : convertNrgToIso;
			for (bool variant : {false, true}) {
				auto image = cdi ? sessionCdi(variant) : sessionNrg(variant);
				writeFile(path, image);
				std::atomic<std::size_t> completed{0};
				CHECK(estimate(path) == expected.size());
				CHECK(convert(path, output.string(), &completed, nullptr));
				CHECK(completed.load() == expected.size() && readFile(output) == expected);
				fs::remove(output);
				std::atomic<bool> observed{false};
				GlobalState::g_operationCancelled = true;
				const bool ok = convert(path, output.string(), nullptr, &observed);
				GlobalState::g_operationCancelled = false;
				CHECK(!ok && observed.load() && !fs::exists(output));
				if (cdi) {
					image[348 * (variant ? 2352 : 2048) + 2] = 2;
				} else {
					image[48 * 2048 + (variant ? 52 : 40) + (variant ? 31 : 23)] = 1;
				}
				writeFile(path, image);
				CHECK(!estimate(path));
				CHECK(!convert(path, output.string(), nullptr, nullptr) && !fs::exists(output));
			}
		}
	}
} // namespace isocmd_tests
