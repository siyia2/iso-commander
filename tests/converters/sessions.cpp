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
	static std::string sessionNrg(bool wide, unsigned sessions = 2, bool audio = false,
	                              unsigned secondLba = 174) {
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
			be(i == 1 ? secondLba : 174 * i, 4);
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
	static std::string sessionCdi(bool raw, unsigned sessions = 2, bool audio = false,
	                              unsigned secondLba = 174) {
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
			fixtureLE(track, 0x48 + 9, i == 1 ? secondLba : i * 174, 4);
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
		for (const auto* signature : {"xCD001z", "xCD001\1", "\1CD001z"}) {
			auto stray = combined;
			auto promoted = expected;
			stray.replace(189 * 2048, 7, signature);
			promoted.replace(189 * 2048, 7, signature);
			writeFile(flat, stray);
			CHECK(isocmd_sessions::Image::finishFlat(flat, nullptr));
			CHECK(readFile(flat) == promoted);
		}
		auto invalid = combined;
		invalid[194 * 2048] = 0;
		writeFile(flat, invalid);
		CHECK(isocmd_sessions::Image::finishFlat(flat, nullptr));
		CHECK(readFile(flat) == invalid);
		for (unsigned length : {0u, 4096u}) {
			invalid = combined;
			sessionBoth(invalid, 194 * 2048 + 10, length, 4);
			writeFile(flat, invalid);
			CHECK(isocmd_sessions::Image::finishFlat(flat, nullptr));
			CHECK(readFile(flat) == invalid);
		}
		fs::remove(flat);
	}

	/** @brief A rejected boot record and its primary descriptor belong to the same set. */
	static void checkOversizedSet(const fs::path& dir) {
		const auto path = (dir / "boot-set.iso").string();
		auto last = dataSession(174);
		// Move the little-endian path table to make room for a leading boot record.
		last.replace(22 * 2048, 2048, last, 18 * 2048, 2048);
		fixtureLE(last, 16 * 2048 + 140, 196, 4);
		last.replace(17 * 2048, 4096, last, 16 * 2048, 4096);
		last.replace(16 * 2048, 2048, std::string(2048, '\0'));
		last.replace(16 * 2048 + 1, 6, "CD001\1");
		const auto image = dataSession(0) + std::string(150 * 2048, '\0') + last + std::string(2048, '\0');
		writeFile(path, image);
		CHECK(isocmd_sessions::Image::finishFlat(path, nullptr));
		CHECK(readFile(path) == image);
		fs::remove(path);
	}

	/** @brief A valid directory self-entry cannot repair a malformed descriptor root. */
	static void checkDescriptorRoot(const fs::path& dir, const fs::path& output) {
		const auto flat = (dir / "bad-root.iso").string();
		const auto nrg = (dir / "bad-root.nrg").string();
		for (unsigned field : {25u, 32u, 33u}) {
			auto last = dataSession(174);
			last[16 * 2048 + 156 + field] = field == 33 ? 1 : 0;
			const auto image = dataSession(0) + std::string(150 * 2048, '\0') + last;
			writeFile(flat, image);
			CHECK(isocmd_sessions::Image::finishFlat(flat, nullptr));
			CHECK(readFile(flat) == image);

			auto embedded = sessionNrg(false);
			embedded.replace(24 * 2048, last.size(), last);
			writeFile(nrg, embedded);
			CHECK(!estimateNrgIsoBytes(nrg));
			CHECK(!convertNrgToIso(nrg, output.string(), nullptr, nullptr));
			CHECK(!fs::exists(output));
		}
		fs::remove(flat);
		fs::remove(nrg);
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

	/** @brief Preserve the footer and table offset while removing disc descriptor bytes. */
	static void checkDiscDescriptor(const fs::path& dir, const fs::path& output) {
		const auto path = (dir / "disc.cdi").string();
		for (unsigned missing : {1u, 91u}) {
			auto image = sessionCdi(false);
			image.erase(image.size() - 8 - missing, missing);
			fixtureLE(image, image.size() - 4, image.size() - 348 * 2048, 4);
			writeFile(path, image);
			CHECK(!estimateCdiIsoBytes(path));
			CHECK(!convertCdiToIso(path, output.string(), nullptr, nullptr) && !fs::exists(output));
		}
		fs::remove(path);
	}

	/** @brief Reject an incorrect middle LBA before copying any referenced file data. */
	static void checkMiddleAddress(const fs::path& dir, const fs::path& output) {
		for (bool cdi : {false, true}) {
			const auto path = (dir / (cdi ? "shifted.cdi" : "shifted.nrg")).string();
			const auto estimate = cdi ? estimateCdiIsoBytes : estimateNrgIsoBytes;
			const auto convert = cdi ? convertCdiToIso : convertNrgToIso;
			for (bool variant : {false, true}) {
				writeFile(path, cdi ? sessionCdi(variant, 3, false, 175) : sessionNrg(variant, 3, false, 175));
				std::atomic<std::size_t> completed{0};
				CHECK(!estimate(path));
				CHECK(!convert(path, output.string(), &completed, nullptr));
				CHECK(!completed.load() && !fs::exists(output));
				fs::remove(path);
			}
		}
	}

	/** @brief A continuation track within session one needs no separate ISO descriptor set. */
	static void checkContinuationTrack(const fs::path& dir, const fs::path& output) {
		const auto path = (dir / "continuation.nrg").string();
		auto image = sessionNrg(false, 3);
		constexpr auto metadata = 72 * 2048;
		// ETNF occupies 28 bytes and SINF occupies 12. Group the first two tracks.
		image[metadata + 39] = 2;
		image.erase(metadata + 40 + 28, 12);
		const std::string continuation(24 * 2048, 'x');
		image.replace(24 * 2048, continuation.size(), continuation);
		writeFile(path, image);
		const std::string gap(150 * 2048, '\0');
		const auto last = dataSession(348);
		auto expected = dataSession(0) + gap + continuation + gap + last;
		expected.replace(16 * 2048, 2048, last, 16 * 2048, 2048);
		sessionBoth(expected, 16 * 2048 + 80, 372, 4);
		CHECK(estimateNrgIsoBytes(path) == expected.size());
		CHECK(convertNrgToIso(path, output.string(), nullptr, nullptr));
		CHECK(readFile(output) == expected);
		fs::remove(output);
		fs::remove(path);
	}

	/** @brief Only the declared start of the final session can supply the visible descriptors. */
	static void checkFinalContinuation(const fs::path& dir, const fs::path& output) {
		const auto path = (dir / "final-continuation.nrg").string();
		auto image = sessionNrg(false, 3);
		constexpr auto metadata = 72 * 2048;
		// Group tracks two and three under the second SINF declaration.
		image[metadata + 79] = 2;
		image.erase(metadata + 108, 12);
		const std::string continuation(24 * 2048, 'x');
		image.replace(48 * 2048, continuation.size(), continuation);
		writeFile(path, image);
		const std::string gap(150 * 2048, '\0');
		const auto last = dataSession(174);
		auto expected = dataSession(0) + gap + last + gap + continuation;
		expected.replace(16 * 2048, 2048, last, 16 * 2048, 2048);
		sessionBoth(expected, 16 * 2048 + 80, 198, 4);
		CHECK(estimateNrgIsoBytes(path) == expected.size());
		CHECK(convertNrgToIso(path, output.string(), nullptr, nullptr));
		CHECK(readFile(output) == expected);
		fs::remove(output);

		image.replace(24 * 2048, continuation.size(), continuation);
		image.replace(48 * 2048, continuation.size(), dataSession(348));
		writeFile(path, image);
		CHECK(!estimateNrgIsoBytes(path));
		CHECK(!convertNrgToIso(path, output.string(), nullptr, nullptr) && !fs::exists(output));
		fs::remove(path);
	}

	/** @brief Two adjacent tracks hold a single volume, including a file in the second track. */
	static void checkSpanningVolume(const fs::path& dir, const fs::path& output) {
		const auto path = (dir / "spanning.nrg").string();
		auto image = sessionNrg(false, 3);
		constexpr auto metadata = 72 * 2048;
		image[metadata + 79] = 2;
		image.erase(metadata + 108, 12);
		const std::string continuation(24 * 2048, 'x');
		image.replace(48 * 2048, continuation.size(), continuation);
		sessionBoth(image, 40 * 2048 + 80, 48, 4);
		sessionBoth(image, image.find("NEW.TXT;1") - 31, 199, 4);
		// An unstored gap cannot extend the volume.
		writeFile(path, image);
		CHECK(!estimateNrgIsoBytes(path));
		CHECK(!convertNrgToIso(path, output.string(), nullptr, nullptr) && !fs::exists(output));

		image.replace(metadata + 100, 4, "\0\0\0\xc6", 4);
		const auto last = image.substr(24 * 2048, 24 * 2048);
		auto expected = dataSession(0) + std::string(150 * 2048, '\0') + last + continuation;
		expected.replace(16 * 2048, 2048, last, 16 * 2048, 2048);
		sessionBoth(expected, 16 * 2048 + 80, 222, 4);
		writeFile(path, image);
		CHECK(estimateNrgIsoBytes(path) == expected.size());
		std::atomic<std::size_t> completed{0};
		CHECK(convertNrgToIso(path, output.string(), &completed, nullptr));
		CHECK(completed.load() == expected.size() && readFile(output) == expected);
		fs::remove(output);
		fs::remove(path);
	}

	/** @brief Reject invalid metadata before publication or replacement of the original descriptors. */
	static void checkInvalidMetadata(const fs::path& dir, const fs::path& output, const std::string& last) {
		const auto path = (dir / "metadata.iso").string();
		const auto flat = dataSession(0) + std::string(150 * 2048, '\0') + last;
		writeFile(path, flat);
		CHECK(isocmd_sessions::Image::finishFlat(path, nullptr));
		CHECK(readFile(path) == flat);
		for (bool cdi : {false, true}) {
			auto image = cdi ? sessionCdi(false) : sessionNrg(false);
			image.replace((cdi ? 324 : 24) * 2048, last.size(), last);
			writeFile(path, image);
			const auto estimate = cdi ? estimateCdiIsoBytes : estimateNrgIsoBytes;
			const auto convert = cdi ? convertCdiToIso : convertNrgToIso;
			CHECK(!estimate(path));
			CHECK(!convert(path, output.string(), nullptr, nullptr) && !fs::exists(output));
		}
		fs::remove(path);
	}

	/** @brief Only the initial self and parent records may use the reserved identifiers. */
	static void checkRecordEncoding(const fs::path& dir, const fs::path& output) {
		auto last = dataSession(174);
		const auto file = last.find("NEW.TXT;1") - 33;
		// Extend the final record into zero padding by one byte.
		++last[file];
		checkInvalidMetadata(dir, output, last);

		auto record = sessionRecord(195, 3, std::string_view("\0", 1));
		record[25] = 0;
		last.replace(file, 42, record + std::string(8, '\0'));
		checkInvalidMetadata(dir, output, last);
		last[file + 33] = 1;
		checkInvalidMetadata(dir, output, last);
	}

	/** @brief Check reserved flags, identifier padding and empty files with extended attributes. */
	static void checkRecordFields(const fs::path& dir, const fs::path& output) {
		const auto last = dataSession(174);
		const auto file = last.find("NEW.TXT;1") - 33;
		for (const auto offset : {file, std::size_t(16 * 2048 + 156), std::size_t(20 * 2048)}) {
			for (unsigned flag : {0x20u, 0x40u}) {
				auto bad = last;
				bad[offset + 25] |= static_cast<char>(flag);
				checkInvalidMetadata(dir, output, bad);
			}
		}

		auto empty = last;
		empty.replace(file, 42, sessionRecord(197, 0, "AB.TXT;1"));
		empty[file + 1] = 1;
		const auto path = dir / "attributes.iso";
		auto expected = dataSession(0) + std::string(150 * 2048, '\0') + empty;
		writeFile(path, expected);
		expected.replace(16 * 2048, 2048, empty, 16 * 2048, 2048);
		sessionBoth(expected, 16 * 2048 + 80, 198, 4);
		CHECK(isocmd_sessions::Image::finishFlat(path.string(), nullptr));
		CHECK(readFile(path) == expected);
		fs::remove(path);

		auto bad = empty;
		bad[file + 41] = 'X';
		checkInvalidMetadata(dir, output, bad);
		for (unsigned extent : {16u, 100u, 198u}) {
			sessionBoth(empty, file + 2, extent, 4);
			checkInvalidMetadata(dir, output, empty);
		}
	}

	/** @brief Exercise directory headers, volume numbers and consecutive file sections. */
	static void checkDirectoryRecords(const fs::path& dir, const fs::path& output) {
		const auto last = dataSession(174);
		const auto file = last.find("NEW.TXT;1") - 33;
		auto bad = last;
		bad[20 * 2048 + 34] = 0;
		checkInvalidMetadata(dir, output, bad);
		bad = last;
		sessionBoth(bad, 20 * 2048 + 34 + 2, 20, 4);
		checkInvalidMetadata(dir, output, bad);
		bad = last;
		sessionBoth(bad, file + 28, 2, 2);
		checkInvalidMetadata(dir, output, bad);
		bad = last;
		bad[file + 25] = static_cast<char>(128);
		sessionBoth(bad, file + 10, 2048, 4);
		checkInvalidMetadata(dir, output, bad);
		const auto tail = sessionRecord(196, 3, "NEW.TXT;1");
		bad.replace(file + 42, tail.size(), tail);
		bad.replace(22 * 2048, 3, "end");
		const auto path = dir / "sections.iso";
		auto expected = dataSession(0) + std::string(150 * 2048, '\0') + bad;
		writeFile(path, expected);
		expected.replace(16 * 2048, 2048, bad, 16 * 2048, 2048);
		sessionBoth(expected, 16 * 2048 + 80, 198, 4);
		CHECK(isocmd_sessions::Image::finishFlat(path.string(), nullptr));
		CHECK(readFile(path) == expected);
		fs::remove(path);
		auto shortened = bad;
		sessionBoth(shortened, file + 10, 3, 4);
		checkInvalidMetadata(dir, output, shortened);
		bad[file + 42 + 25] = 4;
		checkInvalidMetadata(dir, output, bad);
		bad[file + 42 + 25] = 0;
		bad[file + 42 + 33] = 'X';
		checkInvalidMetadata(dir, output, bad);
	}

	/** @brief Add a reachable child and its Type L and M path records. */
	static std::string nestedSession() {
		auto last = dataSession(174);
		const auto file = last.find("NEW.TXT;1") - 33;
		last.replace(file, 42, sessionRecord(196, 2048, "D") + std::string(8, '\0'));
		const auto records = sessionRecord(196, 2048, std::string_view("\0", 1)) + sessionRecord(194, 2048, "\1");
		last.replace(22 * 2048, records.size(), records);
		sessionBoth(last, 16 * 2048 + 132, 20, 4);
		for (unsigned sector : {18u, 19u}) {
			const auto row = sector * 2048 + 10;
			last[row] = 1;
			last[row + (sector == 18 ? 2 : 5)] = static_cast<char>(196);
			last[row + (sector == 18 ? 6 : 7)] = 1;
			last[row + 8] = 'D';
		}
		return last;
	}

	/** @brief Reject incomplete directory metadata and misplaced descriptor suffixes. */
	static void checkSessionCompleteness(const fs::path& dir, const fs::path& output) {
		auto last = dataSession(174);
		last[16 * 2048 + 881] = 0;
		checkInvalidMetadata(dir, output, last);
		last = dataSession(174);
		// The root record, self and parent agree, but even the self record cannot fit.
		for (unsigned record : {16u * 2048 + 156, 20u * 2048, 20u * 2048 + 34}) {
			sessionBoth(last, record + 10, 1, 4);
		}
		checkInvalidMetadata(dir, output, last);

		last = dataSession(174);
		last[20 * 2048 + 68] = 0;
		sessionBoth(last, last.find("NEW.TXT;1") - 31, 999, 4);
		checkInvalidMetadata(dir, output, last);

		last = nestedSession();
		sessionBoth(last, 16 * 2048 + 132, 10, 4);
		for (unsigned sector : {18u, 19u}) {
			last.replace(sector * 2048 + 10, 10, std::string(10, '\0'));
		}
		checkInvalidMetadata(dir, output, last);

		// A second primary looks like a complete volume if scanned one sector late.
		last = dataSession(174);
		last.replace(22 * 2048, 2048, last, 18 * 2048, 2048);
		fixtureLE(last, 16 * 2048 + 140, 196, 4);
		last.replace(17 * 2048, 4096, last, 16 * 2048, 4096);
		sessionBoth(last, 17 * 2048 + 80, 23, 4);
		last[16 * 2048 + 6] = 2;
		checkInvalidMetadata(dir, output, last);
		last[16 * 2048 + 6] = 1;
		last[16 * 2048 + 156] = 0;
		checkInvalidMetadata(dir, output, last);
	}

	/** @brief A valid root cannot hide broken subsequent path records or optional copies. */
	static void checkPathRecords(const fs::path& dir, const fs::path& output) {
		const auto last = nestedSession();
		const auto path = dir / "paths.iso";
		auto expected = dataSession(0) + std::string(150 * 2048, '\0') + last;
		writeFile(path, expected);
		expected.replace(16 * 2048, 2048, last, 16 * 2048, 2048);
		sessionBoth(expected, 16 * 2048 + 80, 198, 4);
		CHECK(isocmd_sessions::Image::finishFlat(path.string(), nullptr));
		CHECK(readFile(path) == expected);
		fs::remove(path);
		for (unsigned field : {0u, 2u, 6u, 8u, 9u}) {
			auto bad = last;
			bad[18 * 2048 + 10 + field] ^= 1;
			checkInvalidMetadata(dir, output, bad);
		}
		auto copy = last;
		fixtureLE(copy, 16 * 2048 + 144, 197, 4);
		copy.replace(23 * 2048, 2048, last, 18 * 2048, 2048);
		copy[23 * 2048 + 12] ^= 1;
		checkInvalidMetadata(dir, output, copy);
	}

	/** @brief Only the supplementary tree needs the longer interpretation of the size. */
	static std::string dualSession(unsigned start) {
		auto track = dataSession(start);
		track.resize((start ? 226 : 30) * 2048);
		const auto copy = [&](unsigned to, unsigned from) {
			track.replace(to * 2048, 2048, track, from * 2048, 2048);
		};
		copy(22, 18);
		fixtureLE(track, 16 * 2048 + 140, start + 22, 4);
		sessionBoth(track, 16 * 2048 + 80, start ? 220 : 30, 4);
		copy(18, 17);
		copy(17, 16);
		copy(23, 22);
		copy(24, 19);
		copy(25, 20);
		constexpr auto svd = 17 * 2048;
		track[svd] = 2;
		fixtureLE(track, svd + 140, start + 23, 4);
		track[svd + 151] = static_cast<char>(start + 24);
		sessionBoth(track, svd + 158, start + 25, 4);
		fixtureLE(track, 23 * 2048 + 2, start + 25, 4);
		track[24 * 2048 + 5] = static_cast<char>(start + 25);
		for (unsigned offset : {2u, 36u}) {
			sessionBoth(track, 25 * 2048 + offset, start + 25, 4);
		}
		if (start) {
			sessionBoth(track, track.find("NEW.TXT;1", 25 * 2048) - 31, 374, 4);
			track.replace(200 * 2048, 3, "end");
		}
		return track;
	}

	/** @brief Both descriptors must expose the same normalized volume size. */
	static void checkSharedSize(const fs::path& dir) {
		const auto path = dir / "shared-size.iso";
		const auto last = dualSession(174);
		auto expected = dualSession(0) + std::string(144 * 2048, '\0') + last;
		writeFile(path, expected);
		expected.replace(16 * 2048, 4096, last, 16 * 2048, 4096);
		for (unsigned sector : {16u, 17u}) {
			sessionBoth(expected, sector * 2048 + 80, 394, 4);
		}
		CHECK(isocmd_sessions::Image::finishFlat(path.string(), nullptr));
		CHECK(readFile(path) == expected);
		fs::remove(path);
	}

	/** @brief In-range extents still need valid identifiers, directory headers and table roots. */
	static void checkMetadataContents(const fs::path& dir, const fs::path& output) {
		const auto last = dataSession(174);
		const auto file = last.find("NEW.TXT;1") - 33;
		for (unsigned size : {0u, 120u}) {
			auto bad = last;
			bad[file + 32] = static_cast<char>(size);
			checkInvalidMetadata(dir, output, bad);
		}
		auto child = last;
		child.replace(file, 42, sessionRecord(196, 2048, "D") + std::string(8, '\0'));
		checkInvalidMetadata(dir, output, child);
		child.replace(22 * 2048, 2048, last, 20 * 2048, 2048);
		checkInvalidMetadata(dir, output, child);

		auto alias = last;
		fixtureLE(alias, 16 * 2048 + 140, 190, 4);
		checkInvalidMetadata(dir, output, alias);
		for (unsigned sector : {18u, 19u}) {
			auto bad = last;
			bad[sector * 2048 + 2] ^= 1;
			checkInvalidMetadata(dir, output, bad);
		}
	}

	/** @brief Preserve an absolute volume end even when padding also permits a relative length. */
	static void checkPaddedVolume(const fs::path& dir) {
		const auto path = (dir / "padded.iso").string();
		auto last = dataSession(174);
		sessionBoth(last, 16 * 2048 + 80, 198, 4);
		auto image = dataSession(0) + std::string(150 * 2048, '\0') + last;
		image.resize(400 * 2048);
		auto relative = image;
		writeFile(path, image);
		image.replace(16 * 2048, 2048, last, 16 * 2048, 2048);
		CHECK(isocmd_sessions::Image::finishFlat(path, nullptr));
		CHECK(readFile(path) == image);

		// A relative length can also cover the absolute root and fill the remaining track.
		sessionBoth(relative, (174 + 16) * 2048 + 80, 226, 4);
		writeFile(path, relative);
		sessionBoth(image, (174 + 16) * 2048 + 80, 226, 4);
		sessionBoth(image, 16 * 2048 + 80, 400, 4);
		CHECK(isocmd_sessions::Image::finishFlat(path, nullptr));
		CHECK(readFile(path) == image);
		fs::remove(path);
	}

	/** @brief A late file distinguishes a padded session length from an absolute end. */
	static void checkPaddedFiles(const fs::path& dir, const fs::path& output) {
		const auto path = dir / "padded.pdi";
		for (bool nested : {false, true}) {
			auto last = nested ? nestedSession() : dataSession(174);
			last.resize(226 * 2048);
			sessionBoth(last, 16 * 2048 + 80, 220, 4);
			const auto file = nested ? 22 * 2048 + 68 : last.find("NEW.TXT;1") - 33;
			const auto late = sessionRecord(374, 3, "NEW.TXT;1");
			last.replace(file, late.size(), late);
			last.replace(200 * 2048, 3, "new");
			auto expected = dataSession(0) + std::string(150 * 2048, '\0') + last;
			std::string header("TTAFMPVOBCDIMG\1\0", 16);
			header.resize(304);
			writeFile(path, header + expected);
			expected.replace(16 * 2048, 2048, last, 16 * 2048, 2048);
			sessionBoth(expected, 16 * 2048 + 80, 394, 4);
			CHECK(convertPdiToIso(path.string(), output.string(), nullptr, nullptr));
			CHECK(readFile(output) == expected);
			fs::remove(output);
			fs::remove(path);
		}
		CHECK(!isocmd_sessions::Image::finishFlat(path.string(), nullptr));
	}

	/** @brief Invalid file ranges must not replace the last usable flat session or publish embedded output. */
	static void checkSessionExtents(const fs::path& dir, const fs::path& output) {
		const auto flat = (dir / "ranges.iso").string();
		for (unsigned first : {15u, 16u, 17u, 99u, 220u, 23u, 197u}) {
			const auto invalidate = [first](std::string image) {
				const auto record = image.find("NEW.TXT;1") - 33;
				sessionBoth(image, record + 2, first, 4);
				sessionBoth(image, record + 10, 2049, 4);
				return image;
			};
			const auto bytes = invalidate(dataSession(0) + std::string(150 * 2048, '\0') + dataSession(174));
			writeFile(flat, bytes);
			CHECK(isocmd_sessions::Image::finishFlat(flat, nullptr));
			CHECK(readFile(flat) == bytes);
			for (bool cdi : {false, true}) {
				const auto path = (dir / (cdi ? "ranges.cdi" : "ranges.nrg")).string();
				const auto estimate = cdi ? estimateCdiIsoBytes : estimateNrgIsoBytes;
				const auto convert = cdi ? convertCdiToIso : convertNrgToIso;
				writeFile(path, invalidate(cdi ? sessionCdi(false) : sessionNrg(false)));
				std::atomic<std::size_t> completed{0};
				CHECK(!estimate(path));
				CHECK(!convert(path, output.string(), &completed, nullptr));
				CHECK(!completed.load() && !fs::exists(output));
				fs::remove(path);
			}
		}
		fs::remove(flat);
	}

	/** @brief Exercise a final file unit at the boundary and one block beyond it. */
	static void checkInterleavedSession(const fs::path& dir, const fs::path& output) {
		const auto path = (dir / "units.nrg").string();
		auto image = sessionNrg(false);
		const auto record = image.find("NEW.TXT;1") - 33;
		image[record + 26] = image[record + 27] = 1;
		sessionBoth(image, record + 10, 4096, 4);
		writeFile(path, image);
		CHECK(estimateNrgIsoBytes(path) == 198 * 2048);
		CHECK(convertNrgToIso(path, output.string(), nullptr, nullptr));
		CHECK(readFile(output).substr(195 * 2048, 3) == "new");
		fs::remove(output);
		sessionBoth(image, record + 2, 196, 4);
		writeFile(path, image);
		CHECK(!estimateNrgIsoBytes(path));
		CHECK(!convertNrgToIso(path, output.string(), nullptr, nullptr) && !fs::exists(output));
		fs::remove(path);
	}

	/** @brief Invalid table copies must neither promote a flat volume nor publish embedded output. */
	static void checkSessionTables(const fs::path& dir, const fs::path& output) {
		const auto path = (dir / "tables.nrg").string();
		for (unsigned offset : {132u, 140u, 144u, 148u, 152u}) {
			auto last = dataSession(174);
			const auto field = 16 * 2048 + offset;
			if (offset == 132) {
				sessionBoth(last, field, 6 * 2048, 4);
			} else if (offset < 148) {
				fixtureLE(last, field, offset == 140 ? 999 : 99, 4);
			} else {
				last[field + 3] = static_cast<char>(198);
			}
			const auto flat = dataSession(0) + std::string(150 * 2048, '\0') + last;
			writeFile(path, flat);
			CHECK(isocmd_sessions::Image::finishFlat(path, nullptr));
			CHECK(readFile(path) == flat);
			auto image = sessionNrg(false);
			image.replace(24 * 2048, last.size(), last);
			writeFile(path, image);
			CHECK(!estimateNrgIsoBytes(path));
			CHECK(!convertNrgToIso(path, output.string(), nullptr, nullptr) && !fs::exists(output));
		}
		fs::remove(path);
	}

	/** @brief An invalid BCD digit must not alias an otherwise matching TAO address. */
	static void checkCueDigits(const fs::path& dir, const fs::path& output, const std::string& expected) {
		const auto path = (dir / "digits.nrg").string();
		auto image = sessionNrg(false);
		const auto pos = image.size() - 16;
		image.insert(pos, "CUES\0\0\0\20\x41\1\1\0\0\0\2\0\x41\2\1\0\0\0\4\x24", 24);
		writeFile(path, image);
		CHECK(convertNrgToIso(path, output.string(), nullptr, nullptr));
		CHECK(readFile(output) == expected);
		fs::remove(output);
		image[pos + 23] = 0x1e;
		writeFile(path, image);
		CHECK(!estimateNrgIsoBytes(path));
		CHECK(!convertNrgToIso(path, output.string(), nullptr, nullptr) && !fs::exists(output));
		fs::remove(path);
	}

	/** @brief Cue and TAO addresses must agree when both are present. */
	static void checkNrgCue(const fs::path& dir, const fs::path& output, const std::string& expected) {
		const auto path = (dir / "cue.nrg").string();
		for (bool wide : {false, true}) {
			auto image = sessionNrg(wide);
			const auto pos = image.size() - (wide ? 20 : 16);
			image.insert(pos, "CUEX\0\0\0\20\x41\1\1\0\0\0\0\0\x41\2\1\0\0\0\0\xae", 24);
			writeFile(path, image);
			CHECK(estimateNrgIsoBytes(path) == expected.size());
			CHECK(convertNrgToIso(path, output.string(), nullptr, nullptr));
			CHECK(readFile(output) == expected);
			fs::remove(output);
			for (unsigned number : {1u, 2u, 3u}) {
				auto invalid = image;
				invalid[pos + 9] = static_cast<char>(number);
				invalid[pos + 17] = 1;
				writeFile(path, invalid);
				CHECK(!estimateNrgIsoBytes(path));
				CHECK(!convertNrgToIso(path, output.string(), nullptr, nullptr));
				CHECK(!fs::exists(output));
			}
			image[pos + 23] = static_cast<char>(175);
			writeFile(path, image);
			CHECK(!estimateNrgIsoBytes(path));
			CHECK(!convertNrgToIso(path, output.string(), nullptr, nullptr));
			CHECK(!fs::exists(output));
			fs::remove(path);
		}
	}

	/** @brief A later file can be the only reference to the tail of a padded middle session. */
	static void checkReusedTail(const fs::path& dir) {
		const auto path = (dir / "reused-tail.iso").string();
		auto middle = dataSession(174);
		sessionBoth(middle, 16 * 2048 + 80, 220, 4);
		auto image = dataSession(0) + std::string(150 * 2048, '\0') + middle;
		image.resize(550 * 2048);
		image.replace(300 * 2048, 3, "xyz");
		for (unsigned extent : {16u, 18u, 300u, 393u, 394u}) {
			auto last = dataSession(550);
			sessionBoth(last, last.find("OLD.TXT;1") - 33 + 2, extent, 4);
			auto expected = image + last;
			writeFile(path, expected);
			// The longer interpretation ends at 174 + 220, excluding block 394.
			const bool promote = extent >= 18 && extent < 394;
			const auto& visible = promote ? last : middle;
			expected.replace(16 * 2048, 2048, visible, 16 * 2048, 2048);
			sessionBoth(expected, 16 * 2048 + 80, promote ? 574 : 220, 4);
			CHECK(isocmd_sessions::Image::finishFlat(path, nullptr));
			CHECK(readFile(path) == expected);
		}
		fs::remove(path);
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

	/** @brief Request cancellation after reading the final root, with a child still queued. */
	static void checkDirectoryCancellation() {
		struct CancelOnRoot : std::stringbuf {
			using std::stringbuf::stringbuf;
			unsigned reads = 0;

			std::streamsize xsgetn(char* data, std::streamsize count) override {
				const auto pos = pubseekoff(0, std::ios::cur, std::ios::in);
				const auto n = std::stringbuf::xsgetn(data, count);
				// The first read checks the self-entry. The second scans the directory.
				if (pos == 44 * 2048 && ++reads == 2) {
					GlobalState::g_operationCancelled.store(true);
				}
				return n;
			}
		};

		const auto bytes = dataSession(0) + nestedSession();
		CancelOnRoot buffer(bytes, std::ios::in);
		std::istream input(&buffer);
		std::atomic<bool> observed{false};
		isocmd_sessions::Image image(&observed);
		CHECK(image.add(0, 24, 0, 2048, 1, bytes.size()));
		CHECK(image.add(24 * 2048, 24, 174, 2048, 1, bytes.size()));
		const std::array<unsigned, 2> starts{0, 1};
		const bool valid = image.validate(input, starts);
		GlobalState::g_operationCancelled.store(false);
		CHECK(buffer.reads == 2 && !valid && observed.load());
	}

	/** @brief Leave one free sector after the first terminator and add an El Torito record later. */
	static void checkDescriptorGrowth(const fs::path& dir, const fs::path& output) {
		auto first = dataSession(0);
		auto last = dataSession(174);
		for (auto* track : {&first, &last}) {
			track->replace(22 * 2048, 2048, *track, 18 * 2048, 2048);
			fixtureLE(*track, 16 * 2048 + 140, track == &first ? 22 : 196, 4);
			track->replace(18 * 2048, 2048, std::string(2048, '\0'));
		}
		last.replace(18 * 2048, 2048, last, 17 * 2048, 2048);
		last[17 * 2048] = 0;
		last.replace(17 * 2048 + 7, 23, "EL TORITO SPECIFICATION");
		fixtureLE(last, 17 * 2048 + 71, 197, 4);
		last[23 * 2048] = 1;
		fixtureLE(last, 23 * 2048 + 28, 0x55aa, 2);
		fixtureLE(last, 23 * 2048 + 30, 0xaa55, 2);

		const auto path = (dir / "growth.nrg").string();
		for (unsigned variant : {0u, 1u, 2u, 3u, 4u}) {
			auto initial = first;
			auto appended = last;
			if (variant == 1) {
				initial[18 * 2048] = 1;
			} else if (variant == 2) {
				fixtureLE(appended, 17 * 2048 + 71, 100, 4);
			} else if (variant == 3) {
				appended[23 * 2048 + 28] ^= 1;
			} else if (variant == 4) {
				sessionBoth(appended, appended.find("OLD.TXT;1") - 31, 18, 4);
			}
			auto expected = initial + std::string(150 * 2048, '\0') + appended;
			writeFile(path, expected);
			if (!variant) {
				expected.replace(16 * 2048, 3 * 2048, appended, 16 * 2048, 3 * 2048);
				sessionBoth(expected, 16 * 2048 + 80, 198, 4);
			}
			CHECK(isocmd_sessions::Image::finishFlat(path, nullptr));
			CHECK(readFile(path) == expected);
			for (bool cdi : {false, true}) {
				auto image = cdi ? sessionCdi(false) : sessionNrg(false);
				image.replace((cdi ? 150 : 0) * 2048, initial.size(), initial);
				image.replace((cdi ? 324 : 24) * 2048, appended.size(), appended);
				writeFile(path, image);
				const auto convert = cdi ? convertCdiToIso : convertNrgToIso;
				CHECK(convert(path, output.string(), nullptr, nullptr) == !variant);
				if (!variant) {
					CHECK(readFile(output) == expected);
					fs::remove(output);
				}
				CHECK(!fs::exists(output));
			}
		}
		fs::remove(path);
	}

	/** @brief Only the converter owns an extracted file when final inspection is cancelled. */
	static void checkFinalization(const fs::path& dir) {
		const auto path = dir / "final.iso";
		const auto bytes = dataSession(0);
		writeFile(path, bytes);
		std::atomic<bool> observed{false};
		GlobalState::g_operationCancelled.store(true);
		const bool inspected = isocmd_sessions::Image::finishFlat(path.string(), nullptr);
		const bool retained = fs::exists(path);
		const bool finished = isocmd_sessions::Image::finishExtraction(path.string(), &observed);
		GlobalState::g_operationCancelled.store(false);
		CHECK(!inspected && retained && !finished && observed.load() && !fs::exists(path));

		const auto source = dir / "write-only.pdi";
		std::string header("TTAFMPVOBCDIMG\1\0", 16);
		header.resize(304);
		writeFile(source, header + bytes);
		writeFile(path, "old");
		fs::permissions(path, fs::perms::owner_write);
		const bool ok = convertPdiToIso(source.string(), path.string(), nullptr, nullptr);
		CHECK(ok && fs::exists(path));
		fs::permissions(path, fs::perms::owner_read, fs::perm_options::add);
		CHECK(readFile(path) == bytes);
		fs::remove(source);
		fs::remove(path);
	}

	/** @brief Verify logical gap accounting, session selection and malformed table rejection. */
	void checkSessions(const fs::path& dir, const fs::path& output) {
		const auto original = dataSession(0);
		const auto last = dataSession(174);
		auto expected = original + std::string(150 * 2048, '\0') + last;
		expected.replace(16 * 2048, 2048, last, 16 * 2048, 2048);
		expected[16 * 2048 + 80] = expected[16 * 2048 + 87] = static_cast<char>(198);
		checkDirectoryCancellation();
		checkFlatSessions(dir, original, expected);
		checkOversizedSet(dir);
		checkDescriptorGrowth(dir, output);
		checkFinalization(dir);
		checkDescriptorRoot(dir, output);
		checkFlatGaps(dir, 6900, true, true);
		checkFlatGaps(dir, 16383, true, true);
		checkFlatGaps(dir, 16384, true, false);
		checkFlatGaps(dir, 6900, false, false);
		checkThreeSessions(dir, output);
		checkReusedTail(dir);
		checkDiscDescriptor(dir, output);
		checkMiddleAddress(dir, output);
		checkContinuationTrack(dir, output);
		checkFinalContinuation(dir, output);
		checkSpanningVolume(dir, output);
		checkMetadataContents(dir, output);
		checkDirectoryRecords(dir, output);
		checkRecordEncoding(dir, output);
		checkRecordFields(dir, output);
		checkPathRecords(dir, output);
		checkSessionCompleteness(dir, output);
		checkSharedSize(dir);
		checkPaddedVolume(dir);
		checkPaddedFiles(dir, output);
		checkSessionExtents(dir, output);
		checkInterleavedSession(dir, output);
		checkSessionTables(dir, output);
		checkCueDigits(dir, output, expected);
		checkNrgCue(dir, output, expected);
		checkMixedSessions(dir, output);
		for (bool cdi : {false, true}) {
			for (bool variant : {false, true})
				checkSessionVariant(dir, output, cdi, variant, expected);
		}
	}

} // namespace isocmd_tests
