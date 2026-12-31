// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"

import isocmd.backend.converters.api;
import isocmd.backend.converters.decoding.sessions;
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
		std::string image = first + dataSession(174);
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
			be(174 * i, 4);
			be(0, width);
			image.append("SINF\0\0\0\4\0\0\0\1", 12);
		}
		image.append("END!\0\0\0\0", 8);
		image += wide ? "NER5" : "NERO";
		be(2 * first.size(), width);
		return image;
	}

	/** @brief Populate the common CDI session header and descriptor prefix. */
	static void cdiSessionHeader(std::string& header) {
		header[9] = 1;
		header[13] = header[14] = static_cast<char>(0xff);
	}

	static void cdiDescriptorPrefix(std::string& descriptor, unsigned filenameLength) {
		for (unsigned offset : {0u, 1u, 8u, 9u, 10u, 11u})
			descriptor[offset] = static_cast<char>(0xff);
		descriptor[4] = 1;
		descriptor[28 + filenameLength] = 2;
		descriptor[39 + filenameLength] = static_cast<char>(0x80);
		descriptor[46 + filenameLength] = static_cast<char>(0x98);
	}

	static void cdiTrackTrailer(std::string& track) {
		for (unsigned offset : {139u, 140u, 141u, 142u, 143u, 144u, 145u, 146u,
		                        209u, 210u, 211u, 212u})
			track[offset] = static_cast<char>(0xff);
		track[147] = 1;
		track[151] = static_cast<char>(0x80);
		track[155] = 2;
		track[159] = 16;
		fixtureLE(track, 163, 44100, 2);
	}

	/** @brief Construct a CDI 3.5 table with a filename and per-track pregaps. */
	static std::string sessionCdi(bool raw) {
		std::string table(1, '\2'), image;
		for (unsigned i : {0u, 1u}) {
			const auto payload = dataSession(174 * i);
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
			cdiSessionHeader(header);
			std::string track(0xe4 + 8 + 1, '\0');
			cdiDescriptorPrefix(track, 1);
			cdiTrackTrailer(track);
			track[16] = 1;
			track[17] = 'x';
			track[0x31] = 2;
			fixtureLE(track, 0x33, 150, 4);
			fixtureLE(track, 0x37, 24, 4);
			track[0x38 + 9] = 1;
			fixtureLE(track, 0x40 + 9, i, 4);
			fixtureLE(track, 0x44 + 9, i, 4);
			fixtureLE(track, 0x48 + 9, i * 174, 4);
			fixtureLE(track, 0x4c + 9, 174, 4);
			fixtureLE(track, 0x60 + 9, raw ? 2 : 0, 4);
			fixtureLE(track, 0x69 + 9, 174, 4);
			table += header + track;
		}
		std::string finalHeader(15, '\0'), disc(0x5f + 4, '\0');
		cdiSessionHeader(finalHeader);
		cdiDescriptorPrefix(disc, 0);
		disc[51] = disc[54] = disc[58] = 1;
		table += finalHeader + disc;
		fixtureLE(table, table.size() - 8, 0x80000006, 4);
		fixtureLE(table, table.size() - 4, table.size(), 4);
		return image + table;
	}

	/** @brief Verify flat-image reconstruction and unchanged invalid layouts. */
	static void checkFlatSessions(const fs::path& dir, const std::string& original,
	                              const std::string& expected) {
		const auto flat = (dir / "flat-sessions.iso").string();
		writeFile(flat, original);
		CHECK(isocmd_sessions::Image::finishFlat(flat, nullptr));
		CHECK(readFile(flat) == original);
		const auto combined = original + std::string(150 * 2048, '\0') + dataSession(174);
		writeFile(flat, combined);
		CHECK(isocmd_sessions::Image::finishFlat(flat, nullptr));
		CHECK(readFile(flat) == expected);
		auto invalid = combined;
		invalid[194 * 2048] = 0;
		writeFile(flat, invalid);
		CHECK(isocmd_sessions::Image::finishFlat(flat, nullptr));
		CHECK(readFile(flat) == invalid);
		fs::remove(flat);
	}

	/** @brief Explicit NRG session declarations must take precedence over legacy detection. */
	static void checkNrgDeclarations(const std::string& path, const fs::path& output,
	                                 bool variant, const std::string& original) {
		// One usable track but two declared sessions must not silently
		// select the legacy single-track decoder.
		auto incomplete = sessionNrg(variant);
		const auto chunk = variant ? 40u : 28u;
		incomplete.erase(48 * 2048 + chunk + 12, chunk);
		writeFile(path, incomplete);
		CHECK(!estimateNrgIsoBytes(path));
		CHECK(!convertNrgToIso(path, output.string(), nullptr, nullptr) && !fs::exists(output));
		// Removing the second declaration restores legacy selection.
		incomplete.erase(48 * 2048 + chunk + 12, 12);
		writeFile(path, incomplete);
		CHECK(estimateNrgIsoBytes(path) == original.size());
		CHECK(convertNrgToIso(path, output.string(), nullptr, nullptr));
		CHECK(readFile(output) == original);
		fs::remove(output);
	}

	/** @brief Verify conversion, cancellation and malformed metadata for one variant. */
	static void checkSessionVariant(const fs::path& dir, const fs::path& output,
	                                 bool cdi, bool variant, const std::string& expected) {
		const auto path = (dir / (cdi ? "sessions.cdi" : "sessions.nrg")).string();
		const auto estimate = cdi ? estimateCdiIsoBytes : estimateNrgIsoBytes;
		const auto convert = cdi ? convertCdiToIso : convertNrgToIso;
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
		if (!cdi)
			checkNrgDeclarations(path, output, variant, dataSession(0));
		writeFile(path, image);
		CHECK(!estimate(path));
		CHECK(!convert(path, output.string(), nullptr, nullptr) && !fs::exists(output));
	}

	/** @brief Verify logical gap accounting, session selection and malformed table rejection. */
	void checkSessions(const fs::path& dir, const fs::path& output) {
		const auto original = dataSession(0);
		const auto last = dataSession(174);
		auto expected = original + std::string(150 * 2048, '\0') + last;
		expected.replace(16 * 2048, 2048, last, 16 * 2048, 2048);
		expected[16 * 2048 + 80] = expected[16 * 2048 + 87] = static_cast<char>(198);
		checkFlatSessions(dir, original, expected);
		for (bool cdi : {false, true}) {
			for (bool variant : {false, true})
				checkSessionVariant(dir, output, cdi, variant, expected);
		}
	}

} // namespace isocmd_tests
