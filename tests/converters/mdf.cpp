// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"

import isocmd.backend.ops.convert;
import isocmd.backend.converters.api;
import isocmd.backend.ops.shared.results;
import isocmd.frontend.common.output.verbose;
import isocmd.backend.infra.cancellation;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.converters.shared.sizeEstimation;
import isocmd.backend.converters.mdf2iso;

#include "fixtures.h"

namespace isocmd_tests {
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
				if (offset != 0) {
					sector.replace(0, mdfSync.size(), mdfSync);
				}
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
	void checkMdfFixtures(const fs::path& input, const fs::path& output) {
		for (const auto count : {20, 63, 64, 65, 128, 259}) {
			checkMdfBatchLayouts(input, output, count);
		}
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
	void checkMdfInvalidLayouts(const fs::path& input, const fs::path& output) {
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
	void checkMdfIsoSignature(const fs::path& input, const fs::path& output) {
		std::string fixture(2352 * 20, '\0');
		for (std::size_t offset = 0; offset < fixture.size(); offset += 2352) {
			fixture.replace(offset, mdfSync.size(), mdfSync);
		}
		fixture.replace(32768, 8, "\x01" "CD001" "\x01\x00", 8);
		writeFile(input, fixture);
		CHECK(!convertMdfToIso(input.string(), output.string(), nullptr) && !fs::exists(output));
		fixture[32768] = '\x02';
		writeFile(input, fixture);
		std::string expected;
		for (std::size_t offset = 0; offset < fixture.size(); offset += 2352) {
			expected.append(fixture, offset + 16, 2048);
		}
		CHECK(convertMdfToIso(input.string(), output.string(), nullptr));
		CHECK(readFile(output) == expected);
		fs::remove(output);
	}
} // namespace isocmd_tests
