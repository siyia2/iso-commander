// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file converters.cpp
 * @brief Checks conversion backends for estimated sizes, byte-exact output, counters and failure paths.
 */

#include "../common/testHarness.h"

import isocmd.ops.convert;
import isocmd.converters.converterApi;
import isocmd.ops.opResults;
import isocmd.ui.info.verbose;
import isocmd.infra.cancellation;
import isocmd.converters.shared.imageFormat;
import isocmd.converters.shared.sizeEstimation;

namespace {
	// Test executable only: fail precisely one checked array allocation on the
	// calling thread without placing the entire process under memory pressure.
	thread_local int arrayAllocationsUntilFailure = -1;
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
	if (arrayAllocationsUntilFailure == 0) {
		arrayAllocationsUntilFailure = -1;
		return nullptr;
	}
	if (arrayAllocationsUntilFailure > 0) --arrayAllocationsUntilFailure;
	return ::operator new[](size);
}

namespace isocmd_tests {

	/**
	 * @brief Produces a deterministic payload that includes binary and nonuniform data.
	 */
	static std::string repeatPayload(std::string_view pattern, std::size_t size) {

		std::string payload;
		payload.reserve(size);
		while (payload.size() < size) payload.append(pattern.substr(0, size - payload.size()));
		return payload;

	}

	/**
	 * @brief Standard sector synchronization bytes for the MDF fixture.
	 */
	static constexpr std::string_view mdfSync("\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00", 12);

	/**
	 * @brief Data subchannel marker for the MDF fixture.
	 */
	static constexpr std::string_view mdfDataSync("\x80\xc0\x80\x80\x80\x80\x80\xc0\x80\x80\x80\x80", 12);

	/**
	 * @brief Audio subchannel marker for the MDF fixture.
	 */
	static constexpr std::string_view mdfAudioSync("\x80\x80\x80\x80\x80\x80\x80\xc0\x80\x80\x80\x80", 12);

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
			if (i >= skip) image.replace(i * stride + offset, 2048, expected, (i - skip) * 2048, 2048);
		}
		if (blindwrite) {
			image.replace(2336, 16, bwi ? std::string_view("\0\0\0\0\0\0\0\0\0\0\0\x90\0\xc1\0\x12", 16)
			                           : std::string_view("\0\0\0\0\0\0\0\0\0\0\0\x90\0\x48\0\xd8", 16));
			if (stride == 2448) image.replace(2352, 16, "\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x41\x01\0\0", 16);
			else {
				image[2352 + 13] = bwi ? 2 : 0;
				image[2352 + 14] = 1;
			}
		}
		return {std::move(image), std::move(expected)};
	}

	/**
	 * @brief Checks exact sector extraction and estimation for both new converter backends.
	 */
	static void checkLegacySectorFixtures(const fs::path& dir, const fs::path& output) {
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
	static void checkPdiFixtures(const fs::path& dir, const fs::path& output) {
		const auto input = dir / "instant.PDI";
		std::string header(304, '\0');
		header.replace(0, 16, "TTAFMPVOBCDIMG\x01\x00", 16);
		for (const auto stride : {2048u, 2352u}) {
			auto [image, expected] = makeLegacySectorFixture(stride, 0, false, false);
			if (stride == 2352) image[13] = 2; // original PDI first-sector sync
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
	static void checkLegacyCdiFooter(const fs::path& dir, const fs::path& output) {
		const auto input = dir / "footer.cdi";
		const auto [image, expected] = makeLegacySectorFixture(2352, 150, false, false);
		for (const unsigned version : {0x80000004u, 0x80000005u, 0x80000006u}) {
			std::string descriptor(3000, '\0');
			descriptor[0] = descriptor[2] = 1;
			auto appendLe = [&](std::uint32_t n) {
				for (unsigned i = 0; i < 4; ++i) descriptor.push_back(static_cast<char>((n >> (8 * i)) & 0xff));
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
	static void checkLegacyVolumeLayouts(const fs::path& dir, const fs::path& output) {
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
			if (stride == 2352) image[13] = 2;
			checkLegacyVolumeRejection(dir / "malformed.PDI", output, header + image, stride, 0, 304, false, true);
		}
	}

	/**
	 * @brief Bounds unknown CDI track ends while preserving known track padding and boot descriptors.
	 */
	static void checkLegacyCdiVolumeBoundaries(const fs::path& dir, const fs::path& output) {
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
		} else CHECK(!fs::exists(output));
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
			if (stride == 2352) image[13] = 2;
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
			for (unsigned i = 0; i < count; ++i) expected[i * 2048 + 512] = static_cast<char>(i);
			const auto bytes = legacyDescriptorImage(std::move(image), expected, stride, skip, pdi);
			checkLegacyDescriptorResult(input, output, bytes, expected, blindwrite, pdi, true);
			if (stride == 2048 || count != 129) continue;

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
	static void checkLegacyDescriptors(const fs::path& dir, const fs::path& output) {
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
	static void checkConversionOutputNames(const fs::path& dir) {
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

	/**
	 * @brief Exercises sequential extraction for full and partial MDF batches.
	 */
	static void checkMdfBatchLayouts(const fs::path& input, const fs::path& output,
		std::size_t sectorCount) {

		for (const auto& [sectorSize, offset, dataSize] : std::array<std::array<std::size_t, 3>, 3>{{
			{2352, 16, 2048}, {2448, 16, 2048}, {2448, 0, 2352},
		}}) {
			std::string fixture, expected;
			for (std::size_t i = 0; i < sectorCount; ++i) {
				std::string sector(sectorSize, static_cast<char>(0xa5));
				std::string payload = repeatPayload(std::string("MDF\0\xff", 5) + std::to_string(i), dataSize);
				if (offset != 0) sector.replace(0, mdfSync.size(), mdfSync);
				sector.replace(offset, dataSize, payload);
				if (sectorSize == 2448) {
					const auto signature = offset ? mdfDataSync : mdfAudioSync;
					sector.replace(2352, signature.size(), signature);
				}
				fixture += sector;
				expected += payload;
			}
			writeFile(input, fixture);
			std::atomic<std::size_t> completed{0};
			CHECK(estimateConversionBatchBytes({input.string()}, ImageFormat::Mdf) == expected.size());
			CHECK(convertMdfToIso(input.string(), output.string(), &completed));
			CHECK(readFile(output) == expected && completed.load() == expected.size());
			// Ignore an incomplete trailing sector when estimating the total.
			const auto trailing = input.parent_path() / "trailing.mdf";
			writeFile(trailing, fixture + std::string(13, '\0'));
			CHECK(estimateConversionBatchBytes({trailing.string()}, ImageFormat::Mdf) == expected.size());
			completed.store(0);
			CHECK(convertMdfToIso(trailing.string(), output.string(), &completed));
			CHECK(readFile(output) == expected && completed.load() == expected.size());
		}
	}

	/**
	 * @brief Exercises all MDF layouts and checks cancellation and invalid inputs.
	 */
	static void checkMdfFixtures(const fs::path& input, const fs::path& output) {

		for (const auto count : {20, 63, 64, 65, 128, 259})
			checkMdfBatchLayouts(input, output, count);
		fs::remove(output);
		std::atomic<std::size_t> completed{0};
		std::atomic<bool> observedCancelMdf{false};
		GlobalState::g_operationCancelled = true;
		const bool cancelled = convertMdfToIso(input.string(), output.string(), &completed, &observedCancelMdf);
		GlobalState::g_operationCancelled = false;
		CHECK(observedCancelMdf.load());
		CHECK(!cancelled && completed.load() == 0 && !fs::exists(output));
		CHECK(!convertMdfToIso(input.string() + ".missing", output.string(), nullptr));
		writeFile(input, "short MDF");
		CHECK(estimateConversionBatchBytes({input.string()}, ImageFormat::Mdf) == 0);
		// A sync header without the second required sync-pattern read is invalid.
		const auto truncated = input.parent_path() / "truncated.mdf";
		writeFile(truncated, mdfSync);
		CHECK(estimateConversionBatchBytes({truncated.string()}, ImageFormat::Mdf) == 0);
		CHECK(!convertMdfToIso(input.string(), output.string(), nullptr) && !fs::exists(output));
		CHECK(!convertMdfToIso(truncated.string(), output.string(), nullptr) && !fs::exists(output));

	}

	/**
	 * @brief Rejects unknown MDF layouts before producing output or counting bytes.
	 */
	static void checkMdfInvalidLayouts(const fs::path& input, const fs::path& output) {

		const std::string blank(2448 * 20, '\0');
		std::string firstSync = blank;
		firstSync.replace(0, mdfSync.size(), mdfSync);
		std::string secondSync = blank;
		secondSync.replace(2352, mdfSync.size(), mdfSync);
		std::string wrongAudio = firstSync;
		wrongAudio.replace(2352, mdfAudioSync.size(), mdfAudioSync);
		std::string wrongData = blank;
		wrongData.replace(2352, mdfDataSync.size(), mdfDataSync);
		for (const auto& fixture : {blank, std::string(blank.size(), '\xa5'), firstSync, secondSync, wrongAudio, wrongData}) {
			writeFile(input, fixture);
			std::atomic<std::size_t> completed{0};
			CHECK(estimateConversionBatchBytes({input.string()}, ImageFormat::Mdf) == 0);
			CHECK(!convertMdfToIso(input.string(), output.string(), &completed));
			CHECK(completed.load() == 0 && !fs::exists(output));
		}

	}

	/**
	 * @brief Requires the complete original ISO signature, not just CD001.
	 */
	static void checkMdfIsoSignature(const fs::path& input, const fs::path& output) {

		std::string fixture(2352 * 20, '\0');
		for (std::size_t offset = 0; offset < fixture.size(); offset += 2352)
			fixture.replace(offset, mdfSync.size(), mdfSync);
		fixture.replace(32768, 8, "\x01" "CD001" "\x01\x00", 8);
		writeFile(input, fixture);
		CHECK(!convertMdfToIso(input.string(), output.string(), nullptr) && !fs::exists(output));
		fixture[32768] = '\x02';
		writeFile(input, fixture);
		std::string expected;
		for (std::size_t offset = 0; offset < fixture.size(); offset += 2352)
			expected.append(fixture, offset + 16, 2048);
		CHECK(convertMdfToIso(input.string(), output.string(), nullptr));
		CHECK(readFile(output) == expected);
		fs::remove(output);

	}

	/**
	 * @brief Generates NRG metadata independently from the production parser.
	 */
	static void nrgFixtureBe(std::string& bytes, std::uint64_t value, unsigned width) {
		while (width) bytes.push_back(static_cast<char>(value >> (8 * --width)));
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
	static std::string makeNrgFixture(const std::string& payload, std::size_t offset, bool wide, bool dao) {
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
	static void checkNrgMetadata(const fs::path& input, const fs::path& output) {
		const auto payload = repeatPayload(std::string_view("NRG\0\xff", 5), 2048 * 513);
		for (bool wide : {false, true}) {
			for (bool dao : {false, true}) {
				for (std::size_t offset : {0, 4096, 307200}) {
					const auto fixture = makeNrgFixture(payload, offset, wide, dao);
					if (wide && dao) CHECK(fixture.size() == offset + payload.size() + 156);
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
	static void checkNrgLargeOffset(const fs::path& input, const fs::path& output) {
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
	static void checkNrgMalformed(const fs::path& input, const fs::path& output) {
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

	/**
	 * @brief Decodes embedded independent compressed test vectors.
	 */
	static std::string fixtureHex(std::string_view hex) {

		const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
		std::string bytes;
		for (std::size_t i = 0; i < hex.size(); i += 2)
			bytes.push_back(static_cast<char>(digit(hex[i]) * 16 + digit(hex[i + 1])));
		return bytes;

	}

	/**
	 * @brief Writes little-endian fixture fields without relying on packed production structs.
	 */
	static void fixtureLE(std::string& bytes, std::size_t offset, std::uint64_t value, std::size_t width) {

		for (std::size_t i = 0; i < width; ++i) {
			bytes[offset + i] = static_cast<char>(value & 0xff);
			value >>= 8;
		}

	}

	// Compressed bytes generated independently with Python's zlib and LZMA-alone
	// encoders; no Python or compression library is needed at test time.
	/**
	 * @brief Construct a UIF test image from the supplied blocks.
	 */
	static std::string makeUifFixture(unsigned version, bool compressIndex) {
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
		if (compressIndex)
			table = version < 3 ? fixtureHex("789c636080801428cd08c5c80026c68ca44e1c8899a0e2ac400c00255000ef") : fixtureHex("005d00008000ffffffffffffffff00006a977ab16d8d921df00113487964e3fa1bf3456c6bf3a8ffff19900000");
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
	static void checkUifFixtures(const fs::path& input, const fs::path& output) {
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
	static void checkUifFailures(const fs::path& input, const fs::path& output) {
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
	static void checkUifLayout(const fs::path& input, const fs::path& output) {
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
		// Move the zero block over the first sector, leaving a sparse middle sector.
		data = valid;
		fixtureLE(data, table + 36, 0, 4);
		check(data, std::string(4096, '\0') + std::string(123, 'B'));
	}

	// Single-entry fixture with a separately generated compressed payload.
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
	static void checkUifExtended(const fs::path& input, const fs::path& output) {
		// Python/liblzma raw X86 + LZMA1 chain, independent of production decoder.
		const auto payload = fixtureHex("015d00008000ffffffffffffffff0074053c193e10516df9c09ac992053b4600de3c4005825bc2d12638c6732476bc141bf7fd02faef66175aaf7774f89b8ca1c71ffee810c50389c67155a900f3c92f3b61ca0de06e59bf067c17652c7b9f6a2127103d72d2c6f592f634d0ddc4186e3c95b3f42cb82a4636c6d3bfa3202cfb0ac67b725579d4b07a2758de8be6ef90c61b684b042e5347149c555d1ca5aab735ed64ccc94f69d7f6ad8aa31a1b15a12e57fa2ee691e379bfa6e3868f44339d2655fc1627faa948c62ccfc9480b9e0751ac9e710d7a32f3041411c5b52b04b13457c5a02d59bb4492ba68426f4313bd58148c6ab319bb8afaaf289ba1655e001399ff3b91e20eb32f419e8e1a6c0099fa2f57979cf667f419ed7cc32cf109660d9c7e99ae597838360c02424d00b793c799459722b4032c255257be70b94dc0cf3918753091f25a6b487fed734933ec992f582818f3e24cc55e60933493bc0051b7495a0214264535e90700cdfffbfb2440");
		std::string expected;
		for (unsigned i = 0; i < 128; ++i)
			expected += fixtureHex("e810000000e9f0ffffff909090909090");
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

	/**
	 * @brief Computes the fixture header CRC-32 independently of the converter.
	 */
	static std::uint32_t daaFixtureHeaderCrc(std::string_view header) {

		std::uint32_t crc = 0xffffffffu;
		for (const unsigned char byte : header) {
			crc ^= byte;
			for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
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
	static std::string makeDaaFixture(bool modern, bool gbi,
		const std::vector<std::pair<std::string, unsigned>>& chunks,
		std::size_t isoSize, bool invalidLzmaProperties = false) {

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
			if (invalidLzmaProperties) fixture[63] = static_cast<char>(0xff);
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
			for (std::size_t i = headerSize; i < headerSize + indexSize; ++i)
				fixture[i] = static_cast<char>((static_cast<unsigned char>(fixture[i]) ^ (indexSize >> 2)) + (crc & 0xff));
		}
		return fixture;

	}

	/// Cross both decimal width boundaries for all three DAA naming conventions.
	static void checkDaaVolumeWidths(const fs::path& directory, const fs::path& output,
		const std::string& fixture, const std::string& expected, const std::string& header) {

		for (const auto& first : {"series.daa", "series01.daa", "series001.daa"}) {
			const auto path = directory / first;
			const bool legacy = path.stem() == "series";
			const std::size_t width = path.stem() == "series001" ? 3 : 2;
			const auto split = fixture.size() / 2;
			CHECK(fixture.size() - split > 100);
			writeFile(path, fixture.substr(0, split));
			for (unsigned i = 0; i <= 100; ++i) {
				auto number = std::to_string(legacy ? i : i + 2);
				if (number.size() < width) number.insert(0, width - number.size(), '0');
				const auto name = legacy ? "series.d" + number : "series" + number + ".daa";
				writeFile(directory / name, header + fixture.substr(split + i, i == 100 ? std::string::npos : 1));
			}
			std::atomic<std::size_t> completed{0};
			CHECK(convertDaaToIso(path.string(), output.string(), &completed));
			CHECK(readFile(output) == expected && completed.load() == expected.size());
			fs::remove(output);
		}
	}

	/**
	 * @brief Checks that multiple continuation volumes can be read across chunk boundaries.
	 */
	static void checkDaaVolumes(const fs::path& directory, const fs::path& output,
		const std::string& fixture, const std::string& expected) {

		std::string volumeHeader(76, '\0');
		volumeHeader.replace(0, 7, "DAA VOL");
		fixtureLE(volumeHeader, 16, volumeHeader.size(), 4);
		checkDaaVolumeWidths(directory, output, fixture, expected, volumeHeader);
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
			// Exercise the same volumes through the separately linked release CLI.
			if (const auto* sandbox = std::getenv("ISOCMD_TEST_SANDBOX")) {
				const auto dir = fs::path(sandbox) / "multipart";
				std::error_code ec;
				fs::create_directories(dir, ec);
				CHECK(!ec);
				for (const auto& file : {first, second, third, output})
					CHECK(fs::copy_file(file, dir / file.filename(), fs::copy_options::overwrite_existing, ec));
			}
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
				if (value >> kib) return kib;
				break;
			}
		}
		return std::nullopt;

	}

	/**
	 * @brief Exercises truncated header-sized buffers and invalid DEFLATE references.
	 */
	static void checkDaaMalformedSizes(const fs::path& input, const fs::path& output) {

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
			if (before && after) CHECK(*after <= *before + 96u * 1024);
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
	static void checkMalformedDaaDeflate(const fs::path& input, const fs::path& output) {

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
	static void checkCompressedDaaIndex(const fs::path& input, const fs::path& output) {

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
	static void checkCompressedDaaIndexMemory(const fs::path& input, const fs::path& output) {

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
			if (before && after) CHECK(*after <= *before + 12u * 1024);
		}

	}

	/**
	 * @brief Exercise both header byte orders even on little-endian hosts.
	 */
	static void checkDaaByteOrder() {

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
	static void checkDaaFixtures(const fs::path& input, const fs::path& output) {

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
		// Exhaust the range decoder after a valid prefix, with one chunk already written.
		checkFailure(makeDaaFixture(true, false,
			{{raw, 1}, {lzmaStream.substr(0, 10), 0}}, 2 * chunkSize), chunkSize);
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

	/**
	 * @brief Checks concurrent DAA and UIF use of the shared decoders.
	 */
	static void checkSharedDecompression(const fs::path& directory) {
		const auto lzmaStream = fixtureHex(
			"00261685bc45f128cb99fc39e5a7deecbcdefa44ffee3d1fea411f2f85b7c86e26b0aac6f99d8c9ce81af49806b4a73503d950fe6b870ab0fc06dd452616a6f5176743b3575032289b847454b58567d978ffffc0c68000");
		const auto fixedDeflate = fixtureHex("4bcbcc4bccd12d4e4d2ec92f62f89f36ca1b913c00");
		const auto daaExpected = repeatPayload(std::string_view("LZMA regression payload\0\xff", 25), 16384) +
			repeatPayload(std::string_view("final-sector\0\xff", 14), 518);
		const auto uifExpected = std::string(100, 'A') + std::string(4096 - 100, '\0') + std::string(123, 'B');
		const std::array<fs::path, 3> inputs{directory / "shared.daa", directory / "shared2.uif", directory / "shared3.uif"};
		const std::array<fs::path, 3> outputs{directory / "shared-daa.iso", directory / "shared2.iso", directory / "shared3.iso"};
		writeFile(inputs[0], makeDaaFixture(true, false, {{lzmaStream, 0}, {fixedDeflate, 1}}, daaExpected.size()));
		writeFile(inputs[1], makeUifFixture(2, true));
		writeFile(inputs[2], makeUifFixture(3, true));
		std::array<bool, 3> results{};
		std::array<std::atomic<std::size_t>, 3> completed{};
		std::barrier start(3);
		const auto convert = [&](std::size_t i) {
			start.arrive_and_wait();
			const auto backend = i == 0 ? &convertDaaToIso : &convertUifToIso;
			results[i] = backend(inputs[i].string(), outputs[i].string(), &completed[i], nullptr);
		};
		{
			std::jthread daa(convert, 0), uif2(convert, 1), uif3(convert, 2);
		}
		for (std::size_t i = 0; i < inputs.size(); ++i) {
			const auto& expected = i == 0 ? daaExpected : uifExpected;
			CHECK(results[i]);
			CHECK(readFile(outputs[i]) == expected);
			CHECK(completed[i] == expected.size());
		}
	}

	/**
	 * @brief Check mixed results across a full message buffer and a partial tail.
	 */
	static void checkConversionBatch() {

		TempDir tmp;
		std::string sector(2352, 'x');
		sector[15] = 1;
		std::vector<std::string> files, outputs;
		std::mutex mutex;
		std::atomic<std::size_t> bytes{0}, done{0}, failed{0}, skipped{0};
		const ConversionBatchData data{&bytes, &done, &failed, &skipped, &outputs, &mutex};

		clearGlobalVerboseSets();
		files.push_back((tmp.path / "missing.img").string());
		for (int i = 0; i < 51; ++i) {
			auto path = tmp.path / (std::to_string(i) + ".img");
			writeFile(path, sector);
			files.push_back(path.string());
		}
		files.push_back(files[1]);
		convertToISO(files, ImageFormat::Ccd, data);

		CHECK(done == 51 && skipped == 1 && failed == 1);
		CHECK(bytes == 51 * 2048 && outputs.size() == 52);
		CHECK(outputs.front() == outputs.back());
		for (const auto& path : outputs)
			CHECK(readFile(path) == std::string(2048, 'x'));
		CHECK(verboseResults.view().operationCompleted.size() == 51);
		CHECK(verboseResults.view().operationSkipped.size() == 1);
		CHECK(verboseResults.view().operationFailed.size() == 1);
		CHECK(verboseResults.view().operationFailed.begin()->contains("MissingFile"));
		CHECK(verboseResults.view().operationSkipped.begin()->contains("ISOalrExists"));
		clearGlobalVerboseSets();

	}

	/** @brief Exercise full batches, partial tails and markers on either side of a boundary. */
	static void checkCcdBatches(const std::string& input, const std::string& output) {
		std::string raw, expected;
		for (unsigned i = 0; i < 130; ++i) {
			std::string sector(2352, '\0');
			sector[15] = i % 2 ? 2 : 1;
			const std::string data(2048, static_cast<char>(i + 1));
			sector.replace(i % 2 ? 24 : 16, data.size(), data);
			raw += sector;
			expected += data;
		}
		for (const auto count : {63, 64, 65, 128, 129}) {
			const auto offset = count * 2352;
			const auto check = [&](const std::string& image, bool success) {
				writeFile(input, image);
				std::atomic<std::size_t> completed{17};
				CHECK(convertCcdToIso(input, output, &completed) == success);
				CHECK(readFile(output) == expected.substr(0, count * 2048));
				CHECK(completed.load() == 17u + count * 2048u);
			};
			check(raw.substr(0, offset), true);
			check(raw.substr(0, offset + 2351), true);
			auto marked = raw;
			marked[offset + 15] = static_cast<char>(0xe2);
			check(marked, true);
			marked[offset + 15] = 3;
			check(marked, false);
		}
		fs::remove(output);
	}

	/** @brief Check independent LZMA streams and Adler-32 reduction across several batches. */
	static void checkUifReuse(const fs::path& input, const fs::path& output) {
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

	/** @brief Scope allocation fault injection to one backend call. */
	struct ArrayAllocationFault {
		explicit ArrayAllocationFault(int after) { arrayAllocationsUntilFailure = after; }
		~ArrayAllocationFault() { arrayAllocationsUntilFailure = -1; }
	};

	/** @brief Fail each allocation in turn, checking cleanup and a byte-exact retry. */
	static void checkAllocationFailures(const fs::path& input, const fs::path& output,
		const std::string& expected, decltype(&convertUifToIso) convert, int minimumFailures) {
		const auto source = input.string(), destination = output.string();
		// The first checked allocation provides both stream buffers before output creation.
		writeFile(output, "untouched");
		{
			ArrayAllocationFault fault(0);
			CHECK(!convert(source, destination, nullptr, nullptr));
		}
		CHECK(readFile(output) == "untouched");
		fs::remove(output);
		for (int after = 0; after != 32; ++after) {
			bool ok;
			bool injected;
			{
				ArrayAllocationFault fault(after);
				ok = convert(source, destination, nullptr, nullptr);
				injected = arrayAllocationsUntilFailure == -1;
			}
			CHECK(ok == !injected);
			if (!injected) {
				CHECK(after >= minimumFailures);
				CHECK(readFile(output) == expected);
				fs::remove(output);
				return;
			}
			CHECK(!fs::exists(output));
			CHECK(convert(source, destination, nullptr, nullptr));
			CHECK(readFile(output) == expected);
			fs::remove(output);
		}
		CHECK(false); // Every fixture should finish well before 32 allocations.
	}

	/** @brief Check UIF estimation and extraction across both compression methods. */
	static void checkUifAllocationFailures(const fs::path& directory, const fs::path& output) {
		const auto uif = directory / "input.uif";
		const auto expected = std::string(100, 'A') + std::string(4096 - 100, '\0') + std::string(123, 'B');
		for (const unsigned version : {2u, 3u}) {
			for (const bool compressed : {false, true}) {
				writeFile(uif, makeUifFixture(version, compressed));
				const auto source = uif.string();
				for (int after = 0; after < (compressed ? (version == 3 ? 5 : 4) : 3); ++after) {
					std::size_t result;
					{
						ArrayAllocationFault fault(after);
						result = estimateUifIsoBytes(source);
					}
					CHECK(result == 0);
					CHECK(estimateUifIsoBytes(source) == expected.size());
				}
				checkAllocationFailures(uif, output, expected, convertUifToIso, compressed ? 7 : 6);
			}
		}

	}

	/** @brief Exercise allocation failures using valid, independent input fixtures. */
	void converterAllocationFailures() {
		TempDir tmp;
		const auto output = tmp.path / "output.iso";
		const auto daa = tmp.path / "input.daa";
		const std::string raw(16384, 'X');
		writeFile(daa, makeDaaFixture(true, false, {{raw, 1}}, raw.size()));
		checkAllocationFailures(daa, output, raw, convertDaaToIso, 5);

		// The split fixture requires one additional checked allocation for the volume path.
		const auto split = makeDaaFixture(true, false, {{raw, 1}}, raw.size());
		std::string header(76, '\0');
		header.replace(0, 7, "DAA VOL");
		fixtureLE(header, 16, header.size(), 4);
		const auto first = tmp.path / "long-multipart-filename-001.daa";
		writeFile(first, split.substr(0, split.size() / 2));
		writeFile(tmp.path / "long-multipart-filename-002.daa", header + split.substr(split.size() / 2));
		checkAllocationFailures(first, output, raw, convertDaaToIso, 6);

		const auto gbi = tmp.path / "input.gbi";
		writeFile(gbi, makeDaaFixture(true, true, {{raw, 1}}, raw.size()));
		checkAllocationFailures(gbi, output, raw, convertDaaToIso, 5);

		checkUifAllocationFailures(tmp.path, output);

		const auto nrg = tmp.path / "input.nrg";
		writeFile(nrg, makeNrgFixture(raw, 0, true, false));
		{
			ArrayAllocationFault fault(0);
			CHECK(estimateNrgIsoBytes(nrg.string()) == 0);
		}
		CHECK(estimateNrgIsoBytes(nrg.string()) == raw.size());
		checkAllocationFailures(nrg, output, raw, convertNrgToIso, 2);
	}

	/**
	 * @brief Run the conversion fixtures and compare the extracted ISO contents.
	 */
	void conversion() {

		TempDir tmp;
		const auto input = (tmp.path / "image.img").string();
		const auto output = (tmp.path / "converted.iso").string();
		// Run before other converters raise the process-wide peak RSS.
		checkCompressedDaaIndexMemory(tmp.path / "large-index.daa", output);
		checkConversionBatch();
		checkCcdBatches(input, output);
		checkUifReuse(tmp.path / "reuse.uif", output);
		const auto write = [&](const std::string& data) {

			std::ofstream out(input, std::ios::binary | std::ios::trunc);
			out.write(data.data(), data.size()); CHECK(out.good());

		};
		const auto read = [&] {

			std::ifstream in(output, std::ios::binary);
			CHECK(in.good());
			return std::string(std::istreambuf_iterator<char>(in), {});

		};
		std::string raw(2352 * 2, '\0');
		raw[15] = 1; raw[2352 + 15] = 2;
		const auto first = repeatPayload(std::string_view("CCD mode 1\0\xff", 12), 2048);
		const auto second = repeatPayload(std::string_view("CCD mode 2\0\xff", 12), 2048);
		raw.replace(16, 2048, first);
		raw.replace(2352 + 24, 2048, second);
		write(raw);
		std::atomic<std::size_t> completed{0};
		CHECK(estimateConversionBatchBytes({input}, ImageFormat::Ccd) == first.size() + second.size());
		CHECK(convertCcdToIso(input, output, &completed));
		CHECK(read() == first + second && completed.load() == 4096);
		// The end marker stops conversion without writing subsequent sectors.
		std::string endMarker(2352, static_cast<char>(0xa5));
		endMarker[15] = static_cast<char>(0xe2);
		fs::remove(output);
		for (const auto& invalid : {std::string{}, raw.substr(0, 1), raw.substr(0, 2351), endMarker, endMarker + raw}) {
			write(invalid);
			completed = 4096;
			CHECK(!convertCcdToIso(input, output, &completed));
			CHECK(completed.load() == 4096 && !fs::exists(output));
		}
		write(raw.substr(0, 4703));
		CHECK(convertCcdToIso(input, output, nullptr));
		CHECK(read() == first);
		write(raw.substr(0, 2352) + endMarker + raw.substr(2352)); completed = 0;
		CHECK(convertCcdToIso(input, output, &completed));
		CHECK(read() == first && completed.load() == first.size());
		raw[15] = 3; write(raw); completed = 0;
		CHECK(!convertCcdToIso(input, output, &completed));
		CHECK(completed.load() == 0);
		fs::remove(output);
		std::atomic<bool> observedCancelCcd{false};
		GlobalState::g_operationCancelled = true;
		const bool cancelled = convertCcdToIso(input, output, &completed, &observedCancelCcd);
		GlobalState::g_operationCancelled = false;
		CHECK(observedCancelCcd.load());
		CHECK(!cancelled && !fs::exists(output));
		CHECK(!convertCcdToIso(input + ".missing", output, nullptr));
		std::string header(307200, static_cast<char>(0xa5));
		auto payload = repeatPayload(std::string_view("NRG payload\0\xff", 13), 1024 * 1024 + 13);
		payload.replace(32768, 8, "\001CD001\001\000", 8);
		write(header + payload); completed = 0;
		const auto nrg = tmp.path / "image.nrg";
		writeFile(nrg, header + payload);
		CHECK(estimateConversionBatchBytes({nrg.string()}, ImageFormat::Nrg) == payload.size());
		CHECK(convertNrgToIso(input, output, &completed));
		CHECK(read() == payload && completed.load() == payload.size());
		fs::remove(output);
		completed = 0;
		std::atomic<bool> observedCancelNrg{false};
		GlobalState::g_operationCancelled = true;
		const bool nrgCancelled = convertNrgToIso(input, output, &completed, &observedCancelNrg);
		GlobalState::g_operationCancelled = false;
		CHECK(observedCancelNrg.load());
		CHECK(!nrgCancelled && completed.load() == 0 && !fs::exists(output));
		CHECK(!convertNrgToIso(input + ".missing", output, nullptr));
		header.replace(32768, 8, "\001CD001\001\000", 8);
		write(header + payload);
		CHECK(!convertNrgToIso(input, output, nullptr));
		CHECK(!fs::exists(output));

		checkNrgMetadata(nrg, output);
		checkNrgMalformed(nrg, output);
		checkNrgLargeOffset(nrg, output);
		checkMdfFixtures(tmp.path / "image.mdf", output);
		checkMdfInvalidLayouts(tmp.path / "invalid.mdf", output);
		checkMdfIsoSignature(tmp.path / "signature.mdf", output);
		checkDaaByteOrder();
		checkDaaFixtures(tmp.path / "image.daa", output);
		fs::remove(output);
		checkDaaMalformedSizes(tmp.path / "malformed.daa", output);
		checkMalformedDaaDeflate(tmp.path / "malformed-deflate.daa", output);
		checkCompressedDaaIndex(tmp.path / "compressed-index.daa", output);
		checkUifFixtures(tmp.path / "image.UIF", output);
		checkUifFailures(tmp.path / "invalid.uif", output);
		checkUifLayout(tmp.path / "layout.uif", output);
		checkUifExtended(tmp.path / "extended.uif", output);
		checkSharedDecompression(tmp.path);
		fs::remove(output);
		checkLegacySectorFixtures(tmp.path, output);
		checkLegacyCdiFooter(tmp.path, output);
		fs::remove(output);
		checkPdiFixtures(tmp.path, output);
		checkLegacyVolumeLayouts(tmp.path, output);
		checkLegacyCdiVolumeBoundaries(tmp.path, output);
		checkLegacyDescriptors(tmp.path, output);
		checkConversionOutputNames(tmp.path);


	}

	/**
	 * @brief Checks estimator dispatch, sector rounding, and batch totals.
	 */
	void conversionSizeEstimation() {

		TempDir tmp;
		const auto bin = (tmp.path / "raw.BIN").string();
		const auto img = (tmp.path / "raw.img").string();
		const auto ccd = (tmp.path / "raw.CcD").string();
		const auto nrg = (tmp.path / "image.NRG").string();
		const auto mdf = (tmp.path / "image.MDF").string();
		const auto daa = (tmp.path / "image.DAA").string();
		const auto gbi = (tmp.path / "image.GBI").string();
		const auto unknown = (tmp.path / "image.iso").string();
		const auto noExtension = (tmp.path / "image").string();

		writeFile(bin, std::string(2352 * 2 + 17, '\0'));
		writeFile(img, std::string(2352, '\0'));
		writeFile(ccd, std::string(2352 * 3, '\0'));
		writeFile(nrg, makeNrgFixture(std::string(12288, '\0'), 307200, true, true));
		// MDF audio signature: 2448-byte sectors with 2352-byte payloads.
		std::string mdfFixture(2448 * 2 + 17, '\0');
		mdfFixture.replace(2352, mdfAudioSync.size(), mdfAudioSync);
		writeFile(mdf, mdfFixture);
		// Header-only estimates intentionally use the declared uncompressed size.
		writeFile(daa, makeDaaFixture(false, false, {}, 65536));
		writeFile(gbi, makeDaaFixture(true, true, {}, 32768));
		writeFile(unknown, std::string(2352, '\0'));
		writeFile(noExtension, std::string(2352, '\0'));

		const std::vector<std::string> files{bin, img, ccd, nrg, mdf, daa, gbi, unknown, noExtension};
		CHECK(estimateConversionBatchBytes({bin}, ImageFormat::Ccd) == 4096);
		CHECK(estimateConversionBatchBytes({img}, ImageFormat::Ccd) == 2048);
		CHECK(estimateConversionBatchBytes({ccd}, ImageFormat::Ccd) == 0);
		CHECK(estimateConversionBatchBytes(files, ImageFormat::Ccd) == 6144);
		CHECK(estimateConversionBatchBytes(files, {ImageFormat::Mdf, ImageFormat::Mdf}) == 4704);
		CHECK(estimateConversionBatchBytes(files, ImageFormat::Mdf) == 4704);
		CHECK(estimateConversionBatchBytes(files, ImageFormat::Nrg) == 12288);
		CHECK(estimateConversionBatchBytes(files, ImageFormat::Daa) == 98304);
		CHECK(estimateConversionBatchBytes(files, {ImageFormat::Mdf, ImageFormat::Nrg, ImageFormat::Daa}) == 4704 + 12288 + 98304);
		CHECK(estimateConversionBatchBytes({}, {ImageFormat::Mdf, ImageFormat::Nrg, ImageFormat::Daa}) == 0);
		CHECK(estimateConversionBatchBytes({unknown, noExtension}, ImageFormat::Ccd) == 0);

		// Missing files with supported extensions must contribute nothing.
		for (const auto& extension : {"bin", "img", "nrg", "mdf", "daa", "gbi"}) {
			const auto missing = (tmp.path / (std::string("missing.") + extension)).string();
			CHECK(estimateConversionBatchBytes({missing}, ImageFormat::Ccd) == 0);
			CHECK(estimateConversionBatchBytes({missing}, {ImageFormat::Mdf, ImageFormat::Nrg, ImageFormat::Daa}) == 0);
		}

		// Boundary sizes must not underflow or count incomplete raw sectors.
		for (const std::size_t size : {0, 307199, 307200}) {
			writeFile(nrg, std::string(size, '\0'));
			CHECK(estimateConversionBatchBytes({nrg}, ImageFormat::Nrg) == 0);
		}
		writeFile(nrg, std::string(307201, '\0'));
		CHECK(estimateConversionBatchBytes({nrg}, ImageFormat::Nrg) == 0);
		for (const std::size_t size : {0, 2351}) {
			writeFile(bin, std::string(size, '\0'));
			CHECK(estimateConversionBatchBytes({bin}, ImageFormat::Ccd) == 0);
		}
		writeFile(daa, "short DAA");
		CHECK(estimateConversionBatchBytes({daa}, ImageFormat::Daa) == 0);

	}

} // namespace isocmd_tests
