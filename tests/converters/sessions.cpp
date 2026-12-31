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
	/** @brief Encode ISO 9660 integers in both byte orders. */
	static void sessionBoth(std::string& bytes, std::size_t offset, unsigned value, unsigned width) {
		fixtureLE(bytes, offset, value, width);
		for (unsigned i = 0; i < width; ++i)
			bytes[offset + 2 * width - 1 - i] = static_cast<char>(value >> (8 * i));
	}

	/** @brief Small ISO 9660 records with both byte orders and absolute file addresses. */
	static std::string sessionRecord(unsigned extent, unsigned bytes, std::string_view name) {
		std::string record(33 + (name.size() | 1), '\0');
		record[0] = static_cast<char>(record.size());
		sessionBoth(record, 2, extent, 4);
		sessionBoth(record, 10, bytes, 4);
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
		fixtureLE(track, pvd + 140, start + 18, 4);
		for (unsigned i = 0; i < 4; ++i)
			track[pvd + 151 - i] = static_cast<char>((start + 19) >> (8 * i));
		track[18 * 2048] = track[19 * 2048] = 1;
		fixtureLE(track, 18 * 2048 + 2, start + 20, 4);
		for (unsigned i = 0; i < 4; ++i)
			track[19 * 2048 + 5 - i] = static_cast<char>((start + 20) >> (8 * i));
		track[18 * 2048 + 6] = track[19 * 2048 + 7] = 1;
		track.replace(pvd + 156, root.size(), root);
		track[pvd + 881] = 1;
		track.replace(17 * 2048, 7, "\xff" "CD001\1");
		track.replace(20 * 2048, directory.size(), directory);
		track.replace(21 * 2048, 3, start ? "new" : "old");
		return track;
	}

	/** @brief TAO sessions separated by unstored gaps; optionally begin with an audio track. */
	static std::string sessionNrg(bool wide, unsigned sessions = 2, bool audio = false) {
		const auto first = audio ? std::string(24 * 2352, '\0') : dataSession(0);
		std::string image = first;
		for (unsigned i = 1; i < sessions; ++i)
			image += dataSession(174 * i);
		const auto metadata = image.size();
		const auto width = wide ? 8u : 4u;
		const auto be = [&](std::uint64_t n, unsigned count) {
			while (count) {
				image.push_back(static_cast<char>(n >> (8 * --count)));
			}
		};
		for (unsigned i = 0; i < sessions; ++i) {
			image += wide ? "ETN2" : "ETNF";
			be(wide ? 32 : 20, 4);
			be(i ? first.size() + (i - 1) * 24 * 2048 : 0, width);
			be(i ? 24 * 2048 : first.size(), width);
			be(audio && !i ? 7 : 0, 4);
			be(174 * i, 4);
			be(0, width);
			image.append("SINF\0\0\0\4\0\0\0\1", 12);
		}
		image.append("END!\0\0\0\0", 8);
		image += wide ? "NER5" : "NERO";
		be(metadata, width);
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
	static std::string sessionCdi(bool raw, unsigned sessions = 2, bool audio = false) {
		std::string table(1, static_cast<char>(sessions)), image;
		for (unsigned i = 0; i < sessions; ++i) {
			const auto payload = dataSession(174 * i);
			const bool audioTrack = audio && !i;
			const auto stride = raw || audioTrack ? 2352u : 2048u;
			image.append(150 * stride, '\0');
			for (unsigned j = 0; j < 24; ++j) {
				const auto pos = image.size();
				image.resize(pos + stride);
				if (audioTrack) continue;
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
			track[0x38 + 9] = audioTrack ? 0 : 1;
			fixtureLE(track, 0x40 + 9, i, 4);
			fixtureLE(track, 0x44 + 9, i, 4);
			fixtureLE(track, 0x48 + 9, i * 174, 4);
			fixtureLE(track, 0x4c + 9, 174, 4);
			fixtureLE(track, 0x60 + 9, raw || audioTrack ? 2 : 0, 4);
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

	/** @brief Each validated volume renews the search window, even across nonzero gaps. */
	static void checkFlatGaps(const fs::path& dir, unsigned gap, bool validMiddle, bool expectLast) {
		const auto flat = (dir / "long-gaps.iso").string();
		constexpr unsigned middle = 11424;
		const unsigned last = middle + 24 + gap;
		auto image = dataSession(0);
		image.resize(middle * 2048, 'g');
		image += dataSession(middle);
		if (!validMiddle) {
			image[(middle + 20) * 2048] = 0;
		}
		image.resize(last * 2048, 'h');
		image += dataSession(last);
		writeFile(flat, image);
		const auto visible = expectLast ? last : validMiddle ? middle : 0u;
		if (visible) {
			image.replace(16 * 2048, 2048, dataSession(visible), 16 * 2048, 2048);
			sessionBoth(image, 16 * 2048 + 80, visible + 24, 4);
		}
		CHECK(isocmd_sessions::Image::finishFlat(flat, nullptr));
		CHECK(readFile(flat) == image);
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

	/** @brief Three sessions exercise full-width extents and the latest root above LBA 255. */
	static void checkThreeSessions(const fs::path& dir, const fs::path& output) {
		const auto last = dataSession(348);
		const auto gap = std::string(150 * 2048, '\0');
		auto combined = dataSession(0) + gap + dataSession(174) + gap + last;
		auto expected = combined;
		expected.replace(16 * 2048, 2048, last, 16 * 2048, 2048);
		sessionBoth(expected, 16 * 2048 + 80, 372, 4);
		const auto flat = (dir / "three-sessions.iso").string();
		writeFile(flat, combined);
		CHECK(isocmd_sessions::Image::finishFlat(flat, nullptr));
		CHECK(readFile(flat) == expected);
		// The middle volume may already store an absolute end, even when it fits as a length.
		sessionBoth(combined, (174 + 16) * 2048 + 80, 198, 4);
		auto absolute = expected;
		sessionBoth(absolute, (174 + 16) * 2048 + 80, 198, 4);
		writeFile(flat, combined);
		CHECK(isocmd_sessions::Image::finishFlat(flat, nullptr));
		CHECK(readFile(flat) == absolute);
		fs::remove(flat);
		for (bool cdi : {false, true}) {
			for (bool variant : {false, true}) {
				const auto path = (dir / (cdi ? "three.cdi" : "three.nrg")).string();
				writeFile(path, cdi ? sessionCdi(variant, 3) : sessionNrg(variant, 3));
				const auto estimate = cdi ? estimateCdiIsoBytes : estimateNrgIsoBytes;
				const auto convert = cdi ? convertCdiToIso : convertNrgToIso;
				std::atomic<std::size_t> completed{0};
				CHECK(estimate(path) == expected.size());
				CHECK(convert(path, output.string(), &completed, nullptr));
				CHECK(completed.load() == expected.size() && readFile(output) == expected);
				fs::remove(output);
				fs::remove(path);
			}
		}
	}

	/** @brief Audio/data multisession containers are outside the supported data-only layout. */
	static void checkMixedSessions(const fs::path& dir, const fs::path& output) {
		for (bool cdi : {false, true}) {
			for (bool variant : {false, true}) {
				const auto path = (dir / (cdi ? "mixed.cdi" : "mixed.nrg")).string();
				writeFile(path, cdi ? sessionCdi(variant, 2, true) : sessionNrg(variant, 2, true));
				const auto estimate = cdi ? estimateCdiIsoBytes : estimateNrgIsoBytes;
				const auto convert = cdi ? convertCdiToIso : convertNrgToIso;
				std::atomic<std::size_t> completed{0};
				CHECK(!estimate(path));
				CHECK(!convert(path, output.string(), &completed, nullptr));
				CHECK(!completed.load() && !fs::exists(output));
				fs::remove(path);
			}
		}
	}

	/** @brief Verify logical gap accounting, session selection and malformed table rejection. */
	void checkSessions(const fs::path& dir, const fs::path& output) {
		const auto original = dataSession(0);
		const auto last = dataSession(174);
		auto expected = original + std::string(150 * 2048, '\0') + last;
		expected.replace(16 * 2048, 2048, last, 16 * 2048, 2048);
		expected[16 * 2048 + 80] = expected[16 * 2048 + 87] = static_cast<char>(198);
		checkFlatSessions(dir, original, expected);
		checkFlatGaps(dir, 6900, true, true);
		checkFlatGaps(dir, 16383, true, true);
		checkFlatGaps(dir, 16384, true, false);
		checkFlatGaps(dir, 6900, false, false);
		checkThreeSessions(dir, output);
		checkMixedSessions(dir, output);
		for (bool cdi : {false, true}) {
			for (bool variant : {false, true})
				checkSessionVariant(dir, output, cdi, variant, expected);
		}
	}

} // namespace isocmd_tests
