// SPDX-License-Identifier: GPL-3.0-or-later

#include "../common/testHarness.h"
#include "../common/isoVolume.h"

import isocmd.backend.ops.convert;
import isocmd.backend.ops.mounts.paths;
import isocmd.backend.converters.api;
import isocmd.backend.ops.shared.results;
import isocmd.backend.ops.shared.diagnostics;
import isocmd.frontend.util.display.diagnostics;
import isocmd.backend.infra.cancellation;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.converters.shared.sizeEstimation;
import isocmd.backend.converters.daa2iso;

#include "fixtures.h"

namespace isocmd_tests {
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
		for (const auto& path : outputs) {
			CHECK(readFile(path) == std::string(2048, 'x'));
		}
		const auto& results = verboseResults.view();
		CHECK(results.conversionRecords.size() == 53);
		CHECK(results.operationCompleted.empty() && results.operationFailed.empty() && results.operationSkipped.empty());
		CHECK(results.conversionRecords.front().error == diagnostics::Error::MissingFile);
		CHECK(results.conversionRecords.back().outcome == diagnostics::ConversionOutcome::Skipped);
		std::unordered_set<std::string> completed, failures, skips;
		forEachResultLine(MountRecKind::Completed, [&](std::string_view line) { completed.emplace(line); });
		forEachResultLine(MountRecKind::Failed, [&](std::string_view line) { failures.emplace(line); });
		forEachResultLine(MountRecKind::Skipped, [&](std::string_view line) { skips.emplace(line); });
		CHECK(completed.size() == 51);
		CHECK(skips.size() == 1);
		CHECK(failures.size() == 1);
		CHECK(failures.begin()->contains("MissingFile"));
		CHECK(skips.begin()->contains("ISOalrExists"));
		clearGlobalVerboseSets();
	}

	/** @brief A grouped job reports each selected source without inflating the job count. */
	static void checkMemberReports() {
		TempDir tmp;
		const auto cue = (tmp.path / "disc.cue").string();
		const auto first = (tmp.path / "first.bin").string();
		const auto last = (tmp.path / "last.bin").string();
		const auto output = (tmp.path / "disc_cue.iso").string();
		const auto volume = smallIsoVolume();
		writeFile(first, volume);
		writeFile(last, std::string(2352, '\0'));
		writeFile(cue, "FILE first.bin BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n"
			"FILE last.bin BINARY\nTRACK 02 AUDIO\nINDEX 01 00:00:00\n");
		const std::vector<std::string> selected{first, last};
		const std::vector<ConversionTask> tasks{{cue, ImageFormat::Ccd, selected}};
		const auto run = [&](diagnostics::ConversionOutcome outcome, bool silent = false) {
			clearGlobalVerboseSets();
			OperationBatchResults counts;
			std::vector<std::string> outputs;
			runConvertWorkers(tasks, 1, counts, outputs, silent);
			CHECK(counts.completedTasks + counts.skippedTasks + counts.failedTasks == 1);
			CHECK(counts.completedTasks == (outcome == diagnostics::ConversionOutcome::Completed));
			CHECK(counts.skippedTasks == (outcome == diagnostics::ConversionOutcome::Skipped));
			CHECK(counts.failedTasks == (outcome == diagnostics::ConversionOutcome::Failed));
			const auto& rows = verboseResults.view().conversionRecords;
			if (silent) {
				CHECK(rows.empty());
			} else {
				std::vector<std::string> paths;
				for (const auto& row : rows) {
					CHECK(row.outcome == outcome);
					paths.push_back(row.path);
				}
				CHECK(paths == (outcome == diagnostics::ConversionOutcome::Completed ?
					std::vector<std::string>{output} : selected));
			}
			CHECK(outputs == (outcome == diagnostics::ConversionOutcome::Failed ?
				std::vector<std::string>{} : std::vector<std::string>{output}));
		};
		run(diagnostics::ConversionOutcome::Completed);
		CHECK(readFile(output) == volume);
		run(diagnostics::ConversionOutcome::Skipped);
		run(diagnostics::ConversionOutcome::Skipped, true);
		CHECK(readFile(output) == volume);
		CHECK(fs::remove(cue));
		run(diagnostics::ConversionOutcome::Failed);
		CHECK(readFile(output) == volume);
		clearGlobalVerboseSets();
	}

	/** @brief Silent batches still import successful and skipped outputs and count failures. */
	static void checkSilentConversion() {
		TempDir tmp;
		const auto input = (tmp.path / "disc.img").string();
		std::string sector(2352, 'x');
		sector[15] = 1;
		writeFile(input, sector);
		std::vector<std::string> outputs;
		std::mutex mutex;
		OperationBatchResults counts;
		const ConversionBatchData data{&counts.completedBytes, &counts.completedTasks, &counts.failedTasks,
			&counts.skippedTasks, &outputs, &mutex, &counts.cancelledTasks, true};
		clearGlobalVerboseSets();
		convertToISO({input, input, (tmp.path / "missing.img").string()}, ImageFormat::Ccd, data);
		CHECK(counts.completedTasks == 1 && counts.skippedTasks == 1 && counts.failedTasks == 1);
		CHECK(counts.completedBytes == 2048 && counts.cancelledTasks == 0);
		CHECK(outputs.size() == 2 && outputs.front() == outputs.back());
		CHECK(readFile(outputs.front()) == std::string(2048, 'x'));
		CHECK(verboseResults.view().conversionRecords.capacity() == 0);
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
		checkMemberReports();
		checkSilentConversion();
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
		checkSessions(tmp.path, output);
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

		const auto link = tmp.path / "stale.bin";
		fs::create_symlink("raw.BIN", link);
		CHECK(estimateConversionBatchBytes({link.string()}, ImageFormat::Ccd) == 0);
		CHECK(estimateConversionBatchBytes({link.string(), img}, {ImageFormat::Ccd, ImageFormat::Mdf}) == 2048);
		fs::create_directory_symlink(tmp.path, tmp.path / "alias");
		CHECK(estimateConversionBatchBytes({(tmp.path / "alias/raw.BIN").string()}, ImageFormat::Ccd) == 4096);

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
