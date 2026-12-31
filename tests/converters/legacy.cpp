// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"

import isocmd.backend.ops.convert;
import isocmd.backend.converters.api;
import isocmd.backend.infra.cancellation;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.converters.shared.sizeEstimation;

#include "fixtures.h"

namespace isocmd_tests {
	/**
	 * @brief Builds a deterministic single-track image using the original sector layouts.
	 */
	static std::pair<std::string, std::string> makeLegacySectorFixture(std::size_t stride, unsigned skip,
		bool blindwrite, bool bwi,
		unsigned count = 20) {
		std::string expected = repeatPayload("legacy-sector-payload", count * 2048);
		expected.replace(16 * 2048, 8, "\x01" "CD001\x01\x00", 8);
		// ISO 9660 volume space size (fixture counts fit in one byte), and 2048-byte logical block size.
		expected.replace(16 * 2048 + 80, 8, std::string(8, '\0'));
		expected[16 * 2048 + 80] = expected[16 * 2048 + 87] = static_cast<char>(count);
		expected.replace(16 * 2048 + 128, 4, "\0\x08\x08\0", 4);
		std::string image((skip + count) * stride, '\0');
		const std::size_t offset = stride == 2048 ? 0 : 16;
		for (std::size_t i = 0; i < skip + count; ++i) {
			if (offset) {
				image.replace(i * stride, 12, mdfSync);
				image[i * stride + 15] = 1;
			}
			if (i >= skip) {
				image.replace(i * stride + offset, 2048, expected, (i - skip) * 2048, 2048);
			}
		}
		if (blindwrite) {
			image.replace(2336, 16, bwi ? std::string_view("\0\0\0\0\0\0\0\0\0\0\0\x90\0\xc1\0\x12", 16)
			                           : std::string_view("\0\0\0\0\0\0\0\0\0\0\0\x90\0\x48\0\xd8", 16));
			if (stride == 2448) {
				image.replace(2352, 16, "\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x41\x01\0\0", 16);
			} else {
				image[2352 + 13] = bwi ? 2 : 0;
				image[2352 + 14] = 1;
			}
		}
		return {std::move(image), std::move(expected)};
	}


	/** @brief Exercise the embedded two-session CDI audio/data geometry without external images. */
	static void checkCdiAudioData(const fs::path& dir, const fs::path& output) {
		constexpr unsigned audio = 2, lba = audio + 11250, count = 20, physical = count + 2;
		const auto input = dir / "audio-data.cdi";
		auto payload = makeLegacySectorFixture(2048, 0, false, false, count).second;
		const auto both = [](std::string& data, std::size_t offset, unsigned value) {
			fixtureLE(data, offset, value, 4);
			for (unsigned i = 0; i < 4; ++i) data[offset + 7 - i] = data[offset + i];
		};
		both(payload, 16 * 2048 + 158, lba + 19);
		payload.replace(17 * 2048, 2048, std::string(2048, '\0'));
		payload.replace(17 * 2048, 7, "\xff" "CD001\x01", 7);
		const std::size_t base = audio * 2352 + 150 * 2336;
		std::string image(base + physical * 2336, '\0');
		for (unsigned i = 0; i < count; ++i)
			image.replace(base + i * 2336 + 8, 2048, payload, i * 2048, 2048);
		// Form 2 padding outside the declared ISO volume must not enter the output.
		for (unsigned i = count; i < physical; ++i)
			image[base + i * 2336 + 2] = image[base + i * 2336 + 6] = 0x20;
		std::string metadata(400, '\0');
		metadata[0] = 2; metadata[2] = 1;
		constexpr std::string_view marker("\x00\x00\x01\x00\x00\x00\xff\xff\xff\xff\x00\x00\x01\x00\x00\x00\xff\xff\xff\xff", 20);
		constexpr unsigned first = 8, second = 200;
		metadata.replace(first, marker.size(), marker);
		metadata.replace(second, marker.size(), marker);
		fixtureLE(metadata, first + 124, audio, 4);
		fixtureLE(metadata, second + 94, physical, 4);
		fixtureLE(metadata, second + 104, 2, 4);
		fixtureLE(metadata, second + 120, lba, 4);
		fixtureLE(metadata, second + 124, physical + 150, 4);
		fixtureLE(metadata, second + 148, 4, 4);
		fixtureLE(metadata, second + 153, physical + 150, 4);
		fixtureLE(metadata, metadata.size() - 8, 0x80000006, 4);
		fixtureLE(metadata, metadata.size() - 4, metadata.size(), 4);
		image += metadata;
		std::string expected(lba * 2048, '\0');
		expected.replace(16 * 2048, 2 * 2048, payload, 16 * 2048, 2 * 2048);
		both(expected, 16 * 2048 + 80, lba + count);
		expected += payload;
		writeFile(input, image);
		CHECK(estimateCdiIsoBytes(input.string()) == expected.size());
		CHECK(estimateConversionBatchBytes({input.string()}, ImageFormat::Cdi) == expected.size());
		std::atomic<std::size_t> completed{0};
		std::atomic<bool> cancelled{false};
		GlobalState::g_operationCancelled = true;
		const bool converted = convertCdiToIso(input.string(), output.string(), &completed, &cancelled);
		GlobalState::g_operationCancelled = false;
		CHECK(!converted && cancelled.load());
		CHECK(completed == 0 && !fs::exists(output));
		cancelled = false;
		CHECK(convertCdiToIso(input.string(), output.string(), &completed, &cancelled));
		CHECK(completed == expected.size() && readFile(output) == expected);
		fs::remove(output);
		auto malformed = image;
		malformed[image.size() - metadata.size() + second + 148] = 3;
		writeFile(input, malformed);
		CHECK(!estimateCdiIsoBytes(input.string()));
		CHECK(!convertCdiToIso(input.string(), output.string(), nullptr, nullptr) && !fs::exists(output));
		image[base + 19 * 2336 + 2] = image[base + 19 * 2336 + 6] = 0x20;
		writeFile(input, image);
		CHECK(!convertCdiToIso(input.string(), output.string(), nullptr, nullptr) && !fs::exists(output));
	}

	/**
	 * @brief Checks exact sector extraction and estimation for both new converter backends.
	 */
	void checkLegacySectorFixtures(const fs::path& dir, const fs::path& output) {
		checkCdiAudioData(dir, output);
		for (const auto& [extension, stride, skip] : std::array<std::tuple<std::string_view, std::size_t, unsigned>, 8>{{
			{"B5I", 2352, 150}, {"B5I", 2448, 150}, {"BWI", 2352, 0}, {"BWI", 2448, 0},
			{"CDI", 2048, 150}, {"CDI", 2352, 150}, {"CDI", 2368, 150}, {"CDI", 2448, 150}
		}}) {
			const bool blindwrite = extension != "CDI";
			const auto input = dir / (std::string("legacy.") + std::string(extension));
			const auto [image, expected] = makeLegacySectorFixture(stride, skip, blindwrite, extension == "BWI");
			writeFile(input, image);
			std::atomic<std::size_t> completed{0};
			const auto convert = blindwrite ? &convertB5iToIso : &convertCdiToIso;
			const auto estimate = blindwrite ? &estimateB5iIsoBytes : &estimateCdiIsoBytes;
			CHECK(estimate(input.string()) == expected.size());
			CHECK(estimateConversionBatchBytes({input.string()}, blindwrite ? ImageFormat::B5i : ImageFormat::Cdi) == expected.size());
			CHECK(convert(input.string(), output.string(), &completed, nullptr));
			CHECK(readFile(output) == expected && completed.load() == expected.size());
			fs::remove(output);
			writeFile(input, "invalid");
			CHECK(!estimate(input.string()));
			CHECK(!convert(input.string(), output.string(), nullptr, nullptr) && !fs::exists(output));
		}
	}

	/**
	 * @brief Checks PDI's cooked and raw Mode 1 layouts and malformed input rejection.
	 */
	void checkPdiFixtures(const fs::path& dir, const fs::path& output) {
		const auto input = dir / "instant.PDI";
		std::string header(304, '\0');
		header.replace(0, 16, "TTAFMPVOBCDIMG\x01\x00", 16);
		for (const auto stride : {2048u, 2352u}) {
			auto [image, expected] = makeLegacySectorFixture(stride, 0, false, false);
			if (stride == 2352) {
				image[13] = 2; // original PDI first-sector sync
			}
			writeFile(input, header + image);
			std::atomic<std::size_t> completed{0};
			CHECK(estimatePdiIsoBytes(input.string()) == expected.size());
			CHECK(estimateConversionBatchBytes({input.string()}, ImageFormat::Pdi) == expected.size());
			CHECK(convertPdiToIso(input.string(), output.string(), &completed));
			CHECK(readFile(output) == expected && completed.load() == expected.size());
			fs::remove(output);
			std::atomic<bool> observed{false};
			GlobalState::g_operationCancelled = true;
			const bool result = convertPdiToIso(input.string(), output.string(), nullptr, &observed);
			GlobalState::g_operationCancelled = false;
			CHECK(!result && observed.load() && !fs::exists(output));
			writeFile(input, image); // missing PDI header
			CHECK(!estimatePdiIsoBytes(input.string()));
			CHECK(!convertPdiToIso(input.string(), output.string(), nullptr) && !fs::exists(output));
			if (stride == 2352) {
				auto bad = image;
				bad[19 * stride + 15] = 2;
				writeFile(input, header + bad);
				CHECK(!convertPdiToIso(input.string(), output.string(), nullptr) && !fs::exists(output));
				image[12] = 1; image[13] = static_cast<char>(0x82); image[15] = 0x61;
				writeFile(input, header + image); // RAW16 signature rejected upstream
				CHECK(!estimatePdiIsoBytes(input.string()));
				CHECK(!convertPdiToIso(input.string(), output.string(), nullptr) && !fs::exists(output));
			}
		}
		writeFile(input, header);
		CHECK(!estimatePdiIsoBytes(input.string()));
		CHECK(!convertPdiToIso(input.string(), output.string(), nullptr) && !fs::exists(output));
	}

	/**
	 * @brief Checks CDI footer boundaries, rejects multiple tracks, and verifies cleanup.
	 */
	void checkLegacyCdiFooter(const fs::path& dir, const fs::path& output) {
		const auto input = dir / "footer.cdi";
		const auto [image, expected] = makeLegacySectorFixture(2352, 150, false, false);
		for (const unsigned version : {0x80000004u, 0x80000005u, 0x80000006u}) {
			std::string descriptor(3000, '\0');
			descriptor[0] = descriptor[2] = 1;
			auto appendLe = [&](std::uint32_t n) {
				for (unsigned i = 0; i < 4; ++i) {
					descriptor.push_back(static_cast<char>((n >> (8 * i)) & 0xff));
				}
			};
			appendLe(version);
			appendLe(version == 0x80000006u ? 3008u : static_cast<std::uint32_t>(image.size()));
			writeFile(input, image + descriptor);
			CHECK(estimateCdiIsoBytes(input.string()) == expected.size());
			CHECK(convertCdiToIso(input.string(), output.string(), nullptr));
			CHECK(readFile(output) == expected);
			fs::remove(output);
			descriptor[2] = 2;
			writeFile(input, image + descriptor);
			CHECK(!convertCdiToIso(input.string(), output.string(), nullptr) && !fs::exists(output));
		}
		std::string bad = image;
		bad[169 * 2352 + 15] = 2;
		writeFile(input, bad);
		CHECK(!convertCdiToIso(input.string(), output.string(), nullptr) && !fs::exists(output));
		writeFile(input, image);
		std::atomic<std::size_t> completed{0};
		std::atomic<bool> observed{false};
		GlobalState::g_operationCancelled = true;
		const bool result = convertCdiToIso(input.string(), output.string(), &completed, &observed);
		GlobalState::g_operationCancelled = false;
		CHECK(!result && observed.load() && !completed.load() && !fs::exists(output));
	}

	/**
	 * @brief Rejects truncated volumes and malformed descriptors in every new sector layout.
	 */
	static void checkLegacyVolumeRejection(const fs::path& input, const fs::path& output,
		std::string image, std::size_t stride, unsigned skip,
		std::size_t base, bool blindwrite, bool pdi) {
		const auto convert = pdi ? &convertPdiToIso : blindwrite ? &convertB5iToIso : &convertCdiToIso;
		const auto estimate = pdi ? &estimatePdiIsoBytes : blindwrite ? &estimateB5iIsoBytes : &estimateCdiIsoBytes;
		const auto descriptor = base + (skip + 16) * stride + (stride == 2048 ? 0 : 16);
		const auto reject = [&](std::string_view malformed) {
			writeFile(input, malformed);
			CHECK(estimate(input.string()) == 0);
			std::atomic<std::size_t> completed{0};
			CHECK(!convert(input.string(), output.string(), &completed, nullptr));
			CHECK(!completed.load() && !fs::exists(output));
		};
		reject(std::string_view(image).substr(0, image.size() - 1));
		reject(std::string_view(image).substr(0, image.size() - stride));
		auto malformed = image;
		malformed[descriptor] = 0x7f;
		reject(malformed);
		malformed = image;
		malformed[descriptor + 87] = 21; // mismatched both-endian volume size
		reject(malformed);
		malformed = image;
		malformed[descriptor + 80] = malformed[descriptor + 87] = 21;
		reject(malformed); // declared volume exceeds complete sectors
		malformed = image;
		malformed[descriptor + 129] = malformed[descriptor + 130] = 0;
		reject(malformed); // zero logical block size
	}

	/**
	 * @brief Applies the malformed-volume tests to the supported layouts.
	 */
	void checkLegacyVolumeLayouts(const fs::path& dir, const fs::path& output) {
		for (const auto& [extension, stride, skip] : std::array<std::tuple<std::string_view, std::size_t, unsigned>, 8>{{
			{"B5I", 2352, 150}, {"B5I", 2448, 150}, {"BWI", 2352, 0}, {"BWI", 2448, 0},
			{"CDI", 2048, 150}, {"CDI", 2352, 150}, {"CDI", 2368, 150}, {"CDI", 2448, 150}
		}}) {
			const bool blindwrite = extension != "CDI";
			auto [image, expected] = makeLegacySectorFixture(stride, skip, blindwrite, extension == "BWI");
			checkLegacyVolumeRejection(dir / ("malformed." + std::string(extension)), output,
				std::move(image), stride, skip, 0, blindwrite, false);
		}
		std::string header(304, '\0');
		header.replace(0, 16, "TTAFMPVOBCDIMG\x01\x00", 16);
		for (const auto stride : {2048u, 2352u}) {
			auto [image, expected] = makeLegacySectorFixture(stride, 0, false, false);
			if (stride == 2352) {
				image[13] = 2;
			}
			checkLegacyVolumeRejection(dir / "malformed.PDI", output, header + image, stride, 0, 304, false, true);
		}
	}

	/**
	 * @brief Bounds unknown CDI track ends while preserving known track padding and boot descriptors.
	 */
	void checkLegacyCdiVolumeBoundaries(const fs::path& dir, const fs::path& output) {
		const auto input = dir / "volume.CDI";
		auto [image, expected] = makeLegacySectorFixture(2048, 150, false, false);
		const auto check = [&](std::string_view bytes, std::string_view payload) {
			writeFile(input, bytes);
			CHECK(estimateCdiIsoBytes(input.string()) == payload.size());
			std::atomic<std::size_t> completed{0};
			CHECK(convertCdiToIso(input.string(), output.string(), &completed));
			CHECK(readFile(output) == payload && completed.load() == payload.size());
			fs::remove(output);
		};
		check(image + std::string(4096, 'T'), expected);
		check(image + std::string(13, 'T'), expected);
		// An unknown footer version must not cause metadata to enter the output.
		std::string unknown(4096, 'T');
		unknown.replace(unknown.size() - 8, 8, "\x07\0\0\x80\0\0\0\0", 8);
		check(image + unknown, expected);
		std::string padding(2048, '\0');
		std::string footer(12, '\0');
		footer[0] = footer[2] = 1;
		footer[4] = 6; footer[7] = static_cast<char>(0x80); footer[8] = 12;
		check(image + padding + footer, expected + padding);
		// Without a recognized footer, even sector-shaped trailing bytes are ambiguous.
		const auto [raw, rawExpected] = makeLegacySectorFixture(2352, 150, false, false);
		std::string rawPadding(2352, '\0');
		rawPadding.replace(0, 12, mdfSync);
		rawPadding[15] = 1;
		check(raw + rawPadding, rawExpected);
		check(raw + std::string(5000, 'T'), rawExpected);
		for (const auto stride : {2368u, 2448u}) {
			const auto [extraRaw, extraExpected] = makeLegacySectorFixture(stride, 150, false, false);
			check(extraRaw + unknown, extraExpected);
		}
		check(raw + rawPadding + footer, rawExpected + padding);
		// A recognized footer does not excuse a physically truncated declared volume.
		writeFile(input, raw.substr(0, raw.size() - 2352) + footer);
		CHECK(!estimateCdiIsoBytes(input.string()));
		CHECK(!convertCdiToIso(input.string(), output.string(), nullptr) && !fs::exists(output));
		// A boot record at sector 16 can precede the primary descriptor at sector 17.
		expected.replace(17 * 2048, 2048, expected.substr(16 * 2048, 2048));
		expected[16 * 2048] = 0;
		check(std::string(150 * 2048, '\0') + expected, expected);
	}

	/**
	 * @brief Checks recognition outcomes, exact output, size estimates and progress.
	 */
	static void checkLegacyDescriptorResult(const fs::path& input, const fs::path& output,
		std::string_view image, std::string_view expected,
		bool blindwrite, bool pdi, bool accepted) {
		const auto convert = pdi ? &convertPdiToIso : blindwrite ? &convertB5iToIso : &convertCdiToIso;
		const auto estimate = pdi ? &estimatePdiIsoBytes : blindwrite ? &estimateB5iIsoBytes : &estimateCdiIsoBytes;
		writeFile(input, image);
		std::atomic<std::size_t> completed{0};
		CHECK(estimate(input.string()) == (accepted ? expected.size() : 0));
		CHECK(convert(input.string(), output.string(), &completed, nullptr) == accepted);
		CHECK(completed.load() == (accepted ? expected.size() : 0));
		if (accepted) {
			CHECK(readFile(output) == expected);
			fs::remove(output);
		} else {
			CHECK(!fs::exists(output));
		}
	}

	/**
	 * @brief Embeds a replacement payload while retaining the fixture's sector framing.
	 */
	static std::string legacyDescriptorImage(std::string image, std::string_view payload,
		std::size_t stride, unsigned skip, bool pdi) {
		for (std::size_t i = 0; i < payload.size() / 2048; ++i) {
			const auto pos = (skip + i) * stride + (stride == 2048 ? 0 : 16);
			image.replace(pos, 2048, payload, i * 2048, 2048);
		}
		if (pdi) {
			if (stride == 2352) {
				image[13] = 2;
			}
			std::string header(304, '\0');
			header.replace(0, 16, "TTAFMPVOBCDIMG\x01\x00", 16);
			image.insert(0, header);
		}
		return image;
	}

	/** @brief Check batch tails, payload order and progress up to a bad raw sector. */
	static void checkLegacyBatches(const fs::path& input, const fs::path& output,
		std::string_view extension, std::size_t stride, unsigned skip) {
		const bool pdi = extension == "PDI";
		const bool blindwrite = extension == "B5I" || extension == "BWI";
		for (unsigned count : {63u, 64u, 65u, 129u}) {
			auto [image, expected] = makeLegacySectorFixture(stride, skip, blindwrite, extension == "BWI", count);
			for (unsigned i = 0; i < count; ++i) {
				expected[i * 2048 + 512] = static_cast<char>(i);
			}
			const auto bytes = legacyDescriptorImage(std::move(image), expected, stride, skip, pdi);
			checkLegacyDescriptorResult(input, output, bytes, expected, blindwrite, pdi, true);
			if (stride == 2048 || count != 129) {
				continue;
			}

			const auto convert = pdi ? &convertPdiToIso : blindwrite ? &convertB5iToIso : &convertCdiToIso;
			for (unsigned index : {63u, 64u, 65u, 128u}) {
				auto bad = bytes;
				const auto start = (pdi ? 304 : 0) + (skip + index) * stride;
				bad[start + (index % 2 ? 15 : 0)] = 2;
				writeFile(input, bad);
				std::atomic<std::size_t> completed{17};
				CHECK(!convert(input.string(), output.string(), &completed, nullptr));
				CHECK(completed.load() == 17 + index * 2048);
				CHECK(!fs::exists(output));
			}
		}
	}

	/**
	 * @brief Probes descriptor recognition limits and CDI's known/unknown track-end distinction.
	 */
	void checkLegacyDescriptors(const fs::path& dir, const fs::path& output) {
		for (const auto& [extension, stride, skip] : std::array<std::tuple<std::string_view, std::size_t, unsigned>, 10>{{
			{"B5I", 2352, 150}, {"B5I", 2448, 150}, {"BWI", 2352, 0}, {"BWI", 2448, 0},
			{"CDI", 2048, 150}, {"CDI", 2352, 150}, {"CDI", 2368, 150}, {"CDI", 2448, 150},
			{"PDI", 2048, 0}, {"PDI", 2352, 0}
		}}) {
			const bool cdi = extension == "CDI", pdi = extension == "PDI", blindwrite = !cdi && !pdi;
			const auto input = dir / ("descriptor." + std::string(extension));
			checkLegacyBatches(input, output, extension, stride, skip);
			const auto [image, expected] = makeLegacySectorFixture(stride, skip, blindwrite, extension == "BWI", 66);
			const auto pvd = expected.substr(16 * 2048, 2048);
			const auto check = [&](std::string_view payload, bool accepted, bool udf = false) {
				const auto bytes = legacyDescriptorImage(image, payload, stride, skip, pdi);
				checkLegacyDescriptorResult(input, output, bytes, payload, blindwrite, pdi, accepted && !(cdi && udf));
				if (cdi) {
					// Known single-track CDI v6 footer establishes the end even without an ISO PVD.
					std::string footer(12, '\0');
					footer[0] = footer[2] = 1;
					footer[4] = 6; footer[7] = static_cast<char>(0x80); footer[8] = 12;
					checkLegacyDescriptorResult(input, output, bytes + footer, payload, false, false, accepted);
				}
			};
			auto noDescriptor = expected;
			noDescriptor.replace(16 * 2048, 2048, std::string(2048, '\0'));
			check(noDescriptor, false);
			for (const unsigned sector : {15u, 16u, 17u, 63u, 64u}) {
				auto payload = noDescriptor;
				payload.replace(sector * 2048, 2048, pvd);
				check(payload, sector >= 16 && sector < 64);
			}
			// Synthetic UDF recognition descriptors, not complete UDF filesystems.
			for (const auto signature : {"NSR02\x01", "NSR03\x01"}) {
				for (const unsigned sector : {17u, 63u, 64u}) {
					auto payload = noDescriptor;
					payload.replace(sector * 2048, 2048, std::string(2048, '\0'));
					payload.replace(sector * 2048 + 1, 6, signature, 6);
					check(payload, sector < 64, true);
				}
			}
		}
	}

	/**
	 * @brief Equal source basenames with different extensions produce independent ISOs.
	 */
	void checkConversionOutputNames(const fs::path& dir) {
		const auto [bwi, expected] = makeLegacySectorFixture(2352, 0, true, true);
		const auto [cdi, cdiExpected] = makeLegacySectorFixture(2048, 150, false, false);
		const auto bwiPath = dir / "collision.BWI";
		const auto cdiPath = dir / "collision.cdi";
		const auto pdiPath = dir / "collision.PDI";
		const auto bwiOutput = dir / "collision_BWI.iso";
		const auto cdiOutput = dir / "collision_cdi.iso";
		const auto pdiOutput = dir / "collision_PDI.iso";
		writeFile(bwiPath, bwi);
		writeFile(cdiPath, cdi);
		std::string header(304, '\0');
		header.replace(0, 16, "TTAFMPVOBCDIMG\x01\x00", 16);
		writeFile(pdiPath, header + expected);
		std::atomic<std::size_t> bytes{0}, done{0}, failed{0}, skipped{0};
		std::vector<std::string> paths;
		std::mutex pathsMutex;
		const ConversionBatchData data{.completedBytes = &bytes, .completedTasks = &done,
		                               .failedTasks = &failed, .skippedTasks = &skipped,
		                               .importableOutputPaths = &paths, .outPathsMutex = &pathsMutex};
		std::barrier start(3);
		std::jthread first([&] { start.arrive_and_wait(); convertToISO({bwiPath.string()}, ImageFormat::B5i, data); });
		std::jthread second([&] { start.arrive_and_wait(); convertToISO({cdiPath.string()}, ImageFormat::Cdi, data); });
		std::jthread third([&] { start.arrive_and_wait(); convertToISO({pdiPath.string()}, ImageFormat::Pdi, data); });
		first.join(); second.join(); third.join();
		CHECK(done == 3 && skipped == 0 && failed == 0 && bytes == 3 * expected.size());
		CHECK(readFile(bwiOutput) == expected && readFile(cdiOutput) == cdiExpected);
		CHECK(readFile(pdiOutput) == expected && !fs::exists(dir / "collision.iso"));
		std::sort(paths.begin(), paths.end());
		CHECK(paths == (std::vector<std::string>{bwiOutput.string(), pdiOutput.string(), cdiOutput.string()}));
		convertToISO({cdiPath.string()}, ImageFormat::Cdi, data);
		CHECK(skipped == 1 && readFile(cdiOutput) == cdiExpected);
		CHECK(paths.size() == 4 && paths.back() == cdiOutput.string());
		fs::remove(bwiOutput);
		// Failure cleanup must not remove another format's ISO.
		auto broken = bwi;
		broken[19 * 2352 + 15] = 2;
		writeFile(bwiPath, broken);
		convertToISO({bwiPath.string()}, ImageFormat::B5i, data);
		CHECK(failed == 1 && !fs::exists(bwiOutput));
		CHECK(readFile(cdiOutput) == cdiExpected && readFile(pdiOutput) == expected);
		fs::remove(cdiOutput);
		const auto missing = dir / "missing.iso";
		fs::create_symlink(missing, cdiOutput);
		convertToISO({cdiPath.string()}, ImageFormat::Cdi, data);
		CHECK(skipped == 2 && fs::is_symlink(cdiOutput) && !fs::exists(missing));
		CHECK(paths.size() == 4);
		// Case-distinct source extensions must remain distinct on case-sensitive filesystems.
		const auto upperCdi = dir / "collision.CDI";
		writeFile(upperCdi, cdi);
		convertToISO({upperCdi.string()}, ImageFormat::Cdi, data);
		CHECK(done == 4 && readFile(dir / "collision_CDI.iso") == cdiExpected);
	}
} // namespace isocmd_tests
