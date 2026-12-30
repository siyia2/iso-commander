// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"

import isocmd.backend.converters.api;
import isocmd.backend.converters.daa2iso;
import isocmd.backend.converters.mdf2iso;
import isocmd.backend.infra.cancellation;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.converters.shared.sizeEstimation;
import isocmd.backend.search.images.discovery;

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

	/** @brief Two ISO volumes separated by 40 sectors of audio. */
	static std::string mixedRaw() {
		return sessionRaw(dataSession(0), "bin") + std::string(40 * 2352, 'A') + sessionRaw(dataSession(64), "img");
	}

	/** @brief Build a three-track Alcohol descriptor with external index records. */
	static std::string mixedMds() {
		std::string table(376, '\0');
		table.replace(0, 16, "MEDIA DESCRIPTOR");
		table[16] = table[20] = 1;
		fixtureLE(table, 80, 88, 4);
		table[96] = table[100] = 1;
		table[98] = table[102] = 3;
		fixtureLE(table, 108, 112, 4);
		for (unsigned i : {0u, 1u, 2u}) {
			const auto pos = 112 + i * 80;
			const auto start = i == 2 ? 64 : i * 24;
			table[pos] = static_cast<char>(i == 0 ? 0xaa : i == 1 ? 0xa9 : 0xac);
			table[pos + 4] = static_cast<char>(i + 1);
			fixtureLE(table, pos + 12, 352 + i * 8, 4);
			fixtureLE(table, pos + 16, 2352, 2);
			fixtureLE(table, pos + 36, start, 4);
			fixtureLE(table, pos + 40, start * 2352, 8);
			fixtureLE(table, pos + 48, 1, 4);
			fixtureLE(table, 356 + i * 8, i == 1 ? 40 : 24, 4);
		}
		return table;
	}

	/** @brief BlindWrite 4 records include variable-length metadata strings. */
	static std::string mixedBwt() {
		std::string table(60, '\0');
		table.replace(0, 19, "BLINDWRITE TOC FILE");
		fixtureLE(table, 43, 3, 4);
		for (unsigned i : {0u, 1u, 2u}) {
			const auto start = i == 2 ? 64 : i * 24;
			std::string track(59, '\0');
			fixtureLE(track, 0, start * 2352, 4);
			track[13] = 1;
			track[17] = i == 0 ? 1 : i == 1 ? 0 : 2;
			track[19] = static_cast<char>(i + 1);
			fixtureLE(track, 28, 150, 4);
			fixtureLE(track, 38, start + (i == 1 ? 40 : 24), 4);
			fixtureLE(track, 47, start, 4);
			table.append(4, '\0');
			table += track;
			table.append(60, '\0');
		}
		return table;
	}

	/** @brief BlindWrite 5 with one file extent and a session containing three tracks. */
	static std::string mixedB5t() {
		std::string table(340, '\0');
		table.replace(0, 16, "BWT5 STREAM SIGN");
		table[50] = table[260] = 1;
		fixtureLE(table, 272, 88 * 2352, 4);
		fixtureLE(table, 312, 88, 4);
		table[324] = table[336] = 1;
		table[326] = table[338] = 3;
		for (unsigned i : {0u, 1u, 2u}) {
			std::string track(72, '\0');
			track[0] = i == 0 ? 2 : i == 1 ? 1 : 4;
			track[12] = static_cast<char>(i + 1);
			fixtureLE(track, 42, i == 2 ? 64 : i * 24, 4);
			fixtureLE(track, 46, i == 1 ? 40 : 24, 4);
			table += track;
		}
		table.append(4, '\0');
		return table + "BWT5 STREAM FOOT";
	}

	/** @brief Nero track-at-once or disc-at-once metadata over identical sector bytes. */
	static std::string mixedNrg(bool dao) {
		auto image = mixedRaw();
		const auto end = image.size();
		const auto be = [&](unsigned value) {
			for (int shift = 24; shift >= 0; shift -= 8) {
				image.push_back(static_cast<char>(value >> shift));
			}
		};
		if (dao) {
			image += "CUEX";
			be(24);
			for (unsigned i : {0u, 1u, 2u}) {
				be(0x41000100 + ((i + 1) << 16));
				be(i == 2 ? 64 : i * 24);
			}
			image += "DAOI";
			be(112);
			image.append(20, '\0');
			image.append("\1\3", 2);
		} else {
			image += "ETNF";
			be(60);
		}
		for (unsigned i : {0u, 1u, 2u}) {
			const auto start = i == 2 ? 64 : i * 24;
			const auto count = i == 1 ? 40 : 24;
			const auto mode = i == 0 ? 5 : i == 1 ? 7 : 6;
			if (dao) {
				image.append(12, '\0');
				image.append("\x09\x30", 2);
				be(mode << 24);
				be(start * 2352);
				be(start * 2352);
				be((start + count) * 2352);
			} else {
				be(start * 2352);
				be(count * 2352);
				be(mode);
				be(start);
				be(0);
			}
		}
		image.append("SINF\0\0\0\4\0\0\0\3END!\0\0\0\0NERO", 24);
		be(static_cast<unsigned>(end));
		return image;
	}

	/** @brief One CDI 3.5 session with Mode 1, audio and XA Form 1. */
	static std::string mixedCdi() {
		std::string table(16, '\0');
		table[0] = 1;
		table[2] = 3;
		for (unsigned i : {0u, 1u, 2u}) {
			std::string t(236, '\0');
			t[0] = t[1] = '\xff';
			t[48] = 2;
			t[54] = t[84] = t[113] = i == 1 ? 40 : 24;
			t[64] = i == 0 ? 1 : i == 1 ? 0 : 2;
			t[76] = static_cast<char>(i);
			t[80] = static_cast<char>(i == 2 ? 64 : i * 24);
			t[104] = 2;
			t[230] = i != 2;
			table += t;
		}
		table.append(15 + 0x5f + 4, '\0');
		fixtureLE(table, table.size() - 8, 0x80000006, 4);
		fixtureLE(table, table.size() - 4, table.size(), 4);
		return mixedRaw() + table;
	}

	/** @brief Extract data on both sides of audio and reject damaged companion metadata. */
	static void checkMixed(const fs::path& dir, const fs::path& output, const std::string& expected) {
		const auto check = [&](std::string ext, auto convert, const std::string& raw,
			std::string suffix = {}, std::string table = {}) {
			const auto input = (dir / ("mixed." + ext)).string();
			const auto side = dir / ("mixed." + suffix);
			const auto format = conversionFormat(ext).value();
			writeFile(input, raw);
			if (!suffix.empty()) {
				writeFile(side, table);
			}
			std::atomic<std::size_t> completed{0};
			CHECK(estimateConversionBatchBytes({input}, format) == expected.size());
			CHECK(convert(input, output.string(), &completed, nullptr));
			CHECK(completed == expected.size() && readFile(output) == expected);
			fs::remove(output);
			if (!suffix.empty()) {
				writeFile(side, table.substr(0, 6));
				CHECK(!estimateConversionBatchBytes({input}, format));
				CHECK(!convert(input, output.string(), nullptr, nullptr) && !fs::exists(output));
				fs::remove(side);
			}
		};
		check("bin", convertCcdToIso, mixedRaw(), "CUE", "FILE \"mixed.bin\" BINARY\n"
			"TRACK 01 MODE1/2352\n INDEX 01 00:00:00\nTRACK 02 AUDIO\n INDEX 01 00:00:24\n"
			"TRACK 03 MODE2/2352\n INDEX 01 00:00:64\n");
		check("img", convertCcdToIso, mixedRaw(), "ccd", "[CloneCD]\nVersion=3\n"
			"[TRACK 1]\nMODE=1\nINDEX 1=0\n[TRACK 2]\nMODE=0\nINDEX 1=24\n[TRACK 3]\nMODE=2\nINDEX 1=64\n");
		check("mdf", convertMdfToIso, mixedRaw(), "mds", mixedMds());
		check("bwi", convertB5iToIso, mixedRaw(), "bwt", mixedBwt());
		check("b5i", convertB5iToIso, mixedRaw(), "b5t", mixedB5t());
		check("nrg", convertNrgToIso, mixedNrg(false));
		check("nrg", convertNrgToIso, mixedNrg(true));
		check("cdi", convertCdiToIso, mixedCdi());
	}


	/** @brief TOC-only CloneCD descriptors emitted without explicit TRACK sections. */
	static std::string tocEntry(unsigned session, const char* point, unsigned control, unsigned lba) {
		return "[Entry 0]\nSession=" + std::to_string(session) + "\nPoint=" + point +
			"\nADR=0x01\nControl=" + std::to_string(control) + "\nPLBA=" + std::to_string(lba) + "\n";
	}

	/** @brief Validate both descriptor and image operands, size estimates and payloads. */
	static void checkTocImage(const fs::path& dir, const fs::path& output, const std::string& raw,
		const std::string& table, const std::string& wanted, bool split = false) {
		const auto img = dir / "toc.img";
		const auto ccd = dir / "toc.ccd";
		const auto part1 = dir / "toc.img.001", part2 = dir / "toc.img.002";
		writeFile(ccd, table);
		if (split) {
			writeFile(part1, raw.substr(0, 2352 + 5));
			writeFile(part2, raw.substr(2352 + 5));
		} else {
			writeFile(img, raw);
		}
		for (const auto& source : {split ? ccd : img, ccd}) {
			std::atomic<std::size_t> completed{0};
			CHECK(estimateConversionBatchBytes({source.string()}, ImageFormat::Ccd) == wanted.size());
			CHECK(convertCcdToIso(source.string(), output.string(), &completed, nullptr));
			CHECK(completed.load() == wanted.size() && readFile(output) == wanted);
			fs::remove(output);
		}
		fs::remove(img);
		fs::remove(part1);
		fs::remove(part2);
		fs::remove(ccd);
	}

	/** @brief Reject incomplete or contradictory TOC entries, lengths and data modes. */
	static void checkTocFailures(const fs::path& dir, const fs::path& output) {
		const auto img = dir / "toc.img", ccd = dir / "toc.ccd";
		const auto header = std::string("[CloneCD]\nVersion=2\n[Disc]\nDataTracksScrambled=0\n");
		const auto track = tocEntry(1, "0x01", 4, 0), leadout = tocEntry(1, "0xa2", 4, 24);
		const auto raw = sessionRaw(dataSession(0), "bin");
		writeFile(img, raw);
		for (const auto& table : {track, leadout, track + track + leadout,
			track + tocEntry(1, "0xa2", 4, 23), tocEntry(1, "0x01", 4, 24) + leadout,
			tocEntry(1, "0x01", 0, 0) + leadout}) {
			writeFile(ccd, header + table);
			CHECK(!estimateConversionBatchBytes({img.string()}, ImageFormat::Ccd));
			CHECK(!convertCcdToIso(img.string(), output.string(), nullptr, nullptr) && !fs::exists(output));
		}
		writeFile(ccd, header + track + leadout);
		writeFile(img, std::string(raw.size(), 'x'));
		CHECK(!convertCcdToIso(img.string(), output.string(), nullptr, nullptr) && !fs::exists(output));
		fs::remove(img);
		fs::remove(ccd);
	}

	/** @brief Aaru-style single/mixed-mode, split IMG and packed or stored session gaps. */
	static void checkTocOnly(const fs::path& dir, const fs::path& output, const std::string& expected) {
		const auto header = std::string("[CloneCD]\nVersion=2\n[Disc]\nDataTracksScrambled=0\n") +
			"[Entry 0]\nSession=1\nPoint=0xa0\nControl=0x04\nPLBA=-150\n";
		const auto track = tocEntry(1, "0x01", 4, 0);
		const auto first = dataSession(0);
		const auto single = header + tocEntry(1, "0xa2", 4, 24) + track;
		checkTocImage(dir, output, sessionRaw(first, "bin"), single, first);
		checkTocImage(dir, output, sessionRaw(first, "img"), single, first);
		const auto mixed = header + tocEntry(1, "0xa2", 4, 88) + track +
			tocEntry(1, "0x02", 0, 24) + tocEntry(1, "0x03", 4, 64);
		checkTocImage(dir, output, mixedRaw(), mixed, expected);
		checkTocImage(dir, output, mixedRaw(), mixed, expected, true);
		const auto sessions = header + tocEntry(1, "0xa2", 4, 24) + track +
			tocEntry(2, "0xa2", 4, 88) + tocEntry(2, "0x02", 4, 64);
		checkTocImage(dir, output, sessionRaw(first, "bin") + sessionRaw(dataSession(64), "img"), sessions, expected);
		checkTocImage(dir, output, mixedRaw(), sessions, expected);
		checkTocFailures(dir, output);
	}

	/** @brief A valid first volume must not mask a hole or a missing declared tail. */
	static void checkCloneChunks(const fs::path& dir, const fs::path& output) {
		const auto ccd = (dir / "chunks.ccd").string();
		const auto first = dir / "chunks.img.001", middle = dir / "chunks.img.002", last = dir / "chunks.img.003";
		const std::string header = "[CloneCD]\nVersion=3\n";
		const std::string track = "[TRACK 1]\nMODE=1\nINDEX 1=0\n";
		const auto data = dataSession(0);
		const auto raw = sessionRaw(data, "bin");
		const auto reject = [&] {
			CHECK(!estimateConversionBatchBytes({ccd}, ImageFormat::Ccd));
			CHECK(!convertCcdToIso(ccd, output.string(), nullptr, nullptr));
			CHECK(!fs::exists(output));
		};
		writeFile(first, raw);
		writeFile(last, raw);
		writeFile(ccd, header + track);
		reject();
		writeFile(ccd, header + tocEntry(1, "0xa2", 4, 72) + track);
		reject();
		writeFile(middle, raw);
		CHECK(estimateConversionBatchBytes({ccd}, ImageFormat::Ccd) == 3 * data.size());
		CHECK(convertCcdToIso(ccd, output.string(), nullptr, nullptr));
		CHECK(readFile(output) == data + data + data);
		fs::remove(output);
		fs::remove(last);
		reject();
		fs::remove(middle);
		fs::remove(first);
		fs::remove(ccd);
	}

	/** @brief The middle absolute end equals the remaining length for equal-sized sessions and gaps. */
	static void checkAbsoluteSessions(const fs::path& dir, const fs::path& output) {
		const auto path = (dir / "absolute.pdi").string();
		std::string header(304, '\0');
		header.replace(0, 16, "TTAFMPVOBCDIMG\1\0", 16);
		for (unsigned gap : {0u, 1u, 24u, 40u}) {
			std::string data;
			for (unsigned i = 0; i < 3; ++i) {
				if (i) {
					data.append(gap * 2048, '\0');
				}
				const auto start = i * (24 + gap);
				auto volume = dataSession(start);
				volume[16 * 2048 + 80] = volume[16 * 2048 + 87] = static_cast<char>(start + 24);
				data += volume;
			}
			writeFile(path, header + data);
			data.replace(16 * 2048, 2048, data, data.size() - 8 * 2048, 2048);
			std::atomic<std::size_t> completed{0};
			CHECK(estimatePdiIsoBytes(path) == data.size());
			CHECK(convertPdiToIso(path, output.string(), &completed, nullptr));
			CHECK(completed.load() == data.size() && readFile(output) == data);
			fs::remove(output);
		}
		fs::remove(path);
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
		auto nonzero = data;
		nonzero.replace(24 * 2048, 40 * 2048, 40 * 2048, 'G');
		auto visible = expected;
		visible.replace(24 * 2048, 40 * 2048, 40 * 2048, 'G');
		check("pdi", header + nonzero, convertPdiToIso, visible);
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

	/** @brief Alcohol footer entries name two parts shared by all three tracks. */
	static std::string splitMds() {
		auto table = mixedMds();
		table.resize(408);
		for (unsigned i : {0u, 1u, 2u}) {
			fixtureLE(table, 160 + i * 80, 2, 4);
			fixtureLE(table, 164 + i * 80, 376, 4);
		}
		fixtureLE(table, 376, 408, 4);
		fixtureLE(table, 392, 414, 4);
		return table.append("*.mdf\0*.md0\0", 12);
	}

	/** @brief Give the final BlindWrite 4 track its own file and reset its byte offset. */
	static std::string splitBwt() {
		auto table = mixedBwt();
		const auto pos = 60 + 2 * 123;
		fixtureLE(table, pos, 8, 4);
		fixtureLE(table, pos + 4, 0, 4);
		return table.insert(pos + 4, "last.bwi");
	}

	/** @brief Put the split inside the first data track of a BlindWrite 5 image. */
	static std::string splitB5t() {
		auto table = mixedB5t();
		table[260] = 2;
		fixtureLE(table, 272, 19 * 2352, 4);
		fixtureLE(table, 312, 19, 4);
		std::string file(52, '\0');
		fixtureLE(file, 4, 69 * 2352, 4);
		fixtureLE(file, 40, 19, 4);
		fixtureLE(file, 44, 69, 4);
		fixtureLE(file, 48, 16, 4);
		for (char ch : std::string("last.b5i")) {
			file += ch;
			file += '\0';
		}
		file.append(4, '\0');
		return table.insert(324, file);
	}

	/** @brief Each physical member and a multi-selection resolve to the same descriptor job. */
	static void checkSplitMembers(const std::string& path, const std::string& first,
		const std::string& last, ImageFormat kind) {
		const std::unordered_set<std::string> expected{path};
		for (auto selected : {std::unordered_set<std::string>{first},
			std::unordered_set<std::string>{last}, std::unordered_set<std::string>{first, last}}) {
			const auto physical = selected;
			ImageMemberGroups members;
			groupImageOperands(selected, kind, &members);
			CHECK(selected == expected);
			CHECK(members.size() == 1 && members.contains(path));
			const auto& names = members.at(path);
			CHECK(std::unordered_set<std::string>(names.begin(), names.end()) == physical);
			CHECK(names.size() == physical.size());
		}
	}

	/** @brief Check descriptor selection, mid-sector reads, alias protection and absent parts. */
	static void checkSplit(const fs::path& dir, const fs::path& output, const std::string& expected) {
		const auto raw = mixedRaw();
		const auto check = [&](std::string descriptor, std::string first, std::string last,
			std::string table, unsigned cut, ImageFormat kind, auto convert) {
			const auto path = (dir / descriptor).string();
			writeFile(path, table);
			writeFile(dir / first, raw.substr(0, cut));
			writeFile(dir / last, raw.substr(cut));
			checkSplitMembers(path, (dir / first).string(), (dir / last).string(), kind);
			std::atomic<std::size_t> completed{0};
			CHECK(estimateConversionBatchBytes({path}, kind) == expected.size());
			CHECK(convert(path, output.string(), &completed, nullptr));
			CHECK(completed == expected.size() && readFile(output) == expected);
			fs::remove(output);
			CHECK(!convert(path, (dir / last).string(), nullptr, nullptr));
			CHECK(readFile(dir / last) == raw.substr(cut));
			fs::remove(dir / last);
			CHECK(!convert(path, output.string(), nullptr, nullptr) && !fs::exists(output));
			fs::remove(dir / first);
			fs::remove(path);
		};
		check("split.cue", "First Track.bin", "last.bin",
			"FILE \"First Track.bin\" BINARY\nTRACK 01 MODE1/2352\n INDEX 01 00:00:00\n"
			"TRACK 02 AUDIO\n INDEX 01 00:00:24\nFILE last.bin BINARY\nTRACK 03 MODE2/2352\n INDEX 01 00:00:00\n",
			64 * 2352, ImageFormat::Ccd, convertCcdToIso);
		check("split.ccd", "split.img.001", "split.img.002", "[CloneCD]\n[TRACK 1]\nMODE=1\nINDEX 1=0\n"
			"[TRACK 2]\nMODE=0\nINDEX 1=24\n[TRACK 3]\nMODE=2\nINDEX 1=64\n",
			16 * 2352 + 41, ImageFormat::Ccd, convertCcdToIso);
		check("split.mds", "split.mdf", "split.md0", splitMds(), 81 * 2352 + 33, ImageFormat::Mdf, convertMdfToIso);
		check("split.bwt", "split.bwi", "last.bwi", splitBwt(), 64 * 2352, ImageFormat::B5i, convertB5iToIso);
		check("split.b5t", "split.b5i", "last.b5i", splitB5t(), 19 * 2352, ImageFormat::B5i, convertB5iToIso);
	}

	/** @brief Reject traversal, duplicate members, symlinks and misaligned track lengths. */
	static void checkSplitSafety(const fs::path& dir, const fs::path& output) {
		const auto cue = (dir / "safety.cue").string();
		const auto first = dir / "safe.bin";
		const auto link = dir / "link.bin";
		writeFile(first, dataSession(0));
		fs::create_symlink(first.filename(), link);
		const auto check = [&](std::string name) {
			writeFile(cue, "FILE safe.bin BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n"
				"FILE \"" + name + "\" BINARY\nTRACK 02 AUDIO\nINDEX 01 00:00:00\n");
			CHECK(!estimateConversionBatchBytes({cue}, ImageFormat::Ccd));
			CHECK(!convertCcdToIso(cue, output.string(), nullptr, nullptr));
			CHECK(!fs::exists(output));
		};
		check("link.bin");
		check("safe.bin");
		check("../safe.bin");
		check(first.string());
		fs::remove(link);
		writeFile(link, std::string(2353, 'x'));
		check("link.bin");
		writeFile(link, std::string(2352, 'x'));
		CHECK(convertCcdToIso(cue, output.string(), nullptr, nullptr));
		CHECK(readFile(output) == dataSession(0));
		fs::remove(output);
		fs::remove(link);
		fs::remove(first);
		fs::remove(cue);
	}

	/** @brief Accept literal filenames and reject unterminated or empty quotes. */
	static void checkCueFilenames(const fs::path& dir, const fs::path& output) {
		const auto cue = (dir / "quoted.cue").string();
		const auto bin = dir / "Track 01.bin";
		const auto payload = dataSession(0);
		writeFile(bin, payload);
		const auto table = [&](std::string_view file) {
			writeFile(cue, "FILE\t" + std::string(file) + "\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n");
		};
		table("\"Track 01.bin\"\tBINARY");
		CHECK(estimateConversionBatchBytes({cue}, ImageFormat::Ccd) == payload.size());
		CHECK(convertCcdToIso(cue, output.string(), nullptr, nullptr));
		CHECK(readFile(output) == payload);
		fs::remove(output);
		for (const auto invalid : {"\"Track 01.bin BINARY", "\"\" BINARY", "\"Track 01.bin\""}) {
			table(invalid);
			CHECK(!estimateConversionBatchBytes({cue}, ImageFormat::Ccd));
			CHECK(!convertCcdToIso(cue, output.string(), nullptr, nullptr) && !fs::exists(output));
		}
		fs::remove(bin);
		fs::remove(cue);
	}

	/** @brief Literal CUE names select the exact sibling even when the inferred name exists. */
	static void checkCueCase(const fs::path& dir, const fs::path& output) {
		const auto cue = (dir / "Exact.cue").string();
		const auto primary = dir / "Exact.bin";
		const auto volume = dataSession(0);
		auto other = volume;
		other.replace(21 * 2048, 3, "alt");
		writeFile(primary, other);
		for (const std::string name : {"exact.bin", "Exact.Bin"}) {
			writeFile(dir / name, volume);
			writeFile(cue, "FILE \"" + name + "\" BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n");
			CHECK(convertCcdToIso(cue, output.string(), nullptr, nullptr));
			CHECK(readFile(output) == volume);
			fs::remove(output);
			fs::remove(dir / name);
			CHECK(!convertCcdToIso(cue, output.string(), nullptr, nullptr) && !fs::exists(output));
		}
		fs::remove(primary);
		fs::remove(cue);
	}

	/** @brief A CUE naming other tracks must not claim an independent same-stem BIN. */
	static void checkUnrelatedCue(const fs::path& dir, const fs::path& output) {
		const auto bin = (dir / "album.bin").string();
		const auto cue = (dir / "album.cue").string();
		const auto first = dataSession(0);
		auto other = first;
		other.replace(21 * 2048, 3, "alt");
		writeFile(bin, sessionRaw(first, "bin"));
		writeFile(dir / "track.bin", other);
		writeFile(cue, "FILE track.bin BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n");
		CHECK(convertCcdToIso(cue, output.string(), nullptr, nullptr));
		CHECK(readFile(output) == other);
		fs::remove(output);
		for (bool missing : {false, true}) {
			if (missing) {
				fs::remove(dir / "track.bin");
				CHECK(!convertCcdToIso(cue, output.string(), nullptr, nullptr));
			}
			CHECK(estimateConversionBatchBytes({bin}, ImageFormat::Ccd) == first.size());
			CHECK(convertCcdToIso(bin, output.string(), nullptr, nullptr));
			CHECK(readFile(output) == first);
			fs::remove(output);
		}
		writeFile(cue, "FILE album.bin BINARY\nTRACK 01 MODE1/2352\n");
		CHECK(!convertCcdToIso(bin, output.string(), nullptr, nullptr) && !fs::exists(output));
		fs::remove(bin);
		fs::remove(cue);
	}

	/** @brief Padding must not hide a late extent or enlarge a genuine absolute volume. */
	static void checkPaddedSession(const fs::path& dir, const fs::path& output) {
		const auto bin = (dir / "padded.bin").string();
		constexpr auto pvd = 16 * 2048;
		for (bool nested : {false, true}) {
			auto last = dataSession(24);
			last.resize(80 * 2048, '\0');
			const auto file = sessionRecord(100, 4, "END.TXT;1");
			const auto sub = sessionRecord(46, 2048, std::string_view("\0", 1));
			auto entry = nested ? sessionRecord(46, 2048, "SUB") : file;
			if (nested) {
				entry[25] = 2;
				const auto directory = sub + sessionRecord(44, 2048, "\1") + file;
				last.replace(22 * 2048, directory.size(), directory);
			}
			const auto offset = 20 * 2048 + 68;
			std::fill(last.begin() + offset, last.begin() + 21 * 2048, '\0');
			last.replace(offset, entry.size(), entry);
			last.replace(76 * 2048, 4, "test");
			for (const int size : {80, 104}) {
				last[pvd + 80] = last[pvd + 87] = static_cast<char>(size);
				for (const int padding : {0, 20, 40}) {
					auto data = dataSession(0) + last + std::string(padding * 2048, '\0');
					writeFile(bin, sessionRaw(data, "bin"));
					data.replace(pvd, 2048, last, pvd, 2048);
					data[pvd + 80] = data[pvd + 87] = 104;
					CHECK(convertCcdToIso(bin, output.string(), nullptr, nullptr));
					CHECK(readFile(output) == data);
					fs::remove(output);
				}
			}
		}
		fs::remove(bin);
	}

	/** @brief A single raw track preserves appended volumes and excludes a terminal marker. */
	static void checkSingleCue(const fs::path& dir, const fs::path& output, const std::string& expected) {
		const auto cue = (dir / "single.cue").string();
		const auto bin = (dir / "single.bin").string();
		writeFile(cue, "FILE single.bin BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n");
		const auto first = dataSession(0);
		const auto raw = sessionRaw(first + std::string(40 * 2048, '\0') + dataSession(64), "bin");
		std::string marker(2352, '\0');
		marker[15] = static_cast<char>(0xe2);
		const auto check = [&](const std::string& source, const std::string& wanted) {
			writeFile(bin, source);
			for (const auto& path : {bin, cue}) {
				std::atomic<std::size_t> completed{0};
				CHECK(estimateConversionBatchBytes({path}, ImageFormat::Ccd) == wanted.size());
				CHECK(convertCcdToIso(path, output.string(), &completed, nullptr));
				CHECK(completed.load() == wanted.size() && readFile(output) == wanted);
				fs::remove(output);
			}
		};
		check(raw, expected);
		check(sessionRaw(first, "bin") + marker, first);
		check(raw + marker, expected);
		writeFile(bin, marker);
		CHECK(!convertCcdToIso(cue, output.string(), nullptr, nullptr) && !fs::exists(output));
		fs::remove(bin);
		fs::remove(cue);
	}

	/** @brief Reject XA Form 2 and conflicting subheader copies without counting their payloads. */
	static void checkStandaloneXa(const fs::path& dir, const fs::path& output) {
		const auto path = (dir / "standalone.img").string();
		const auto data = dataSession(0);
		auto raw = sessionRaw(data, "img");
		writeFile(path, raw);
		CHECK(convertCcdToIso(path, output.string(), nullptr, nullptr));
		CHECK(readFile(output) == data);
		fs::remove(output);
		for (const auto submode : {0, 0x20}) {
			raw[18] = static_cast<char>(submode);
			raw[22] = 0x20;
			writeFile(path, raw);
			std::atomic<std::size_t> completed{0};
			CHECK(!convertCcdToIso(path, output.string(), &completed, nullptr));
			CHECK(completed.load() == 0);
			fs::remove(output);
		}
		fs::remove(path);
	}

	/** @brief Verify logical gap accounting, session selection and malformed table rejection. */
	void checkSessions(const fs::path& dir, const fs::path& output) {
		const auto last = dataSession(64);
		auto expected = dataSession(0) + std::string(40 * 2048, '\0') + last;
		expected.replace(16 * 2048, 2048, last, 16 * 2048, 2048);
		expected[16 * 2048 + 80] = expected[16 * 2048 + 87] = 88;
		checkFlatSessions(dir, output, expected);
		checkAbsoluteSessions(dir, output);
		checkCloneChunks(dir, output);
		checkMixed(dir, output, expected);
		checkTocOnly(dir, output, expected);
		checkSplit(dir, output, expected);
		checkSplitSafety(dir, output);
		checkCueFilenames(dir, output);
		checkCueCase(dir, output);
		checkUnrelatedCue(dir, output);
		checkPaddedSession(dir, output);
		checkSingleCue(dir, output, expected);
		checkStandaloneXa(dir, output);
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
