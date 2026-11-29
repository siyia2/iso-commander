// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file
 * @brief Checks conversion backends for estimated sizes, byte-exact output, counters and failure paths.
 */

#include "../common/testHarness.h"

import isocmd.ops.convert;
import isocmd.core.cancellation;
import isocmd.proc.process;

namespace isocmd_tests {

	/** @brief Creates a small uncompressed CHD v5 fixture with deliberately nonzero padding. */
	static void checkChdFixture(const fs::path& input, const fs::path& output,
	                            std::size_t sectorSize, std::size_t offset,
	                            std::size_t logicalSectors, std::size_t expectedSectors,
	                            std::string_view metadataTag = {}, std::string_view metadata = {}) {

		constexpr std::size_t sectorsPerHunk = 8, payloadSize = 2048;
		const std::size_t hunks = (logicalSectors + sectorsPerHunk - 1) / sectorsPerHunk;
		const std::size_t hunkSize = sectorsPerHunk * sectorSize;
		std::string fixture((hunks + 1) * hunkSize, '\0');
		const auto bigEndian = [&](std::size_t pos, std::uint64_t value, std::size_t bytes) {
			for (std::size_t i = 0; i < bytes; ++i) {
				fixture[pos + bytes - i - 1] = static_cast<char>(value & 0xff);
				value >>= 8;
			}
		};
		fixture.replace(0, 8, "MComprHD");
		bigEndian(8, 124, 4); // Header size.
		bigEndian(12, 5, 4);  // CHD version.
		bigEndian(32, logicalSectors * sectorSize, 8);
		bigEndian(40, 124, 8); // Uncompressed hunk map offset.
		bigEndian(56, hunkSize, 4);
		bigEndian(60, sectorSize, 4);
		for (std::size_t h = 0; h < hunks; ++h) bigEndian(124 + h * 4, h + 1, 4);

		std::string expected;
		for (std::size_t sector = 0; sector < hunks * sectorsPerHunk; ++sector) {
			std::string payload(payloadSize, static_cast<char>('A' + sector % 251));
			if (sector == 16) payload.replace(1, 5, "CD001");
			fixture.replace(hunkSize + sector * sectorSize + offset, payloadSize, payload);
			if (sector < expectedSectors) expected += payload;
		}
		if (!metadata.empty()) {
			const auto pos = fixture.size();
			bigEndian(48, pos, 8);
			fixture.resize(pos + 16, '\0');
			fixture.replace(pos, 4, metadataTag);
			bigEndian(pos + 4, metadata.size() + 1, 4);
			fixture.append(metadata);
			fixture.push_back('\0');
		}
		writeFile(input, fixture);
		std::atomic<std::size_t> completed{0};
		CHECK(calculateTotalBytesForConversions({input.string()}, false, false, true, false) == expected.size());
		CHECK(convertChdToIso(input.string(), output.string(), &completed));
		std::ifstream in(output, std::ios::binary);
		CHECK(in.good());
		const std::string actual(std::istreambuf_iterator<char>(in), {});
		CHECK(actual == expected && completed.load() == expected.size());

	}

	namespace large_chd_fixture {

		constexpr std::size_t sectorSize = 2048, sectorsPerHunk = 8;
		constexpr std::size_t hunkSize = sectorSize * sectorsPerHunk;
		// Exceed the parallel conversion threshold and end in a partial hunk.
		constexpr std::size_t logicalSectors = (1ULL << 30) / sectorSize + 3;
		constexpr std::size_t expectedSize = logicalSectors * sectorSize;
		constexpr std::size_t hunks = (logicalSectors + sectorsPerHunk - 1) / sectorsPerHunk;
		constexpr std::size_t patterns = 67, headerSize = 124;
		constexpr std::size_t firstDataBlock = (headerSize + hunks * 4 + hunkSize - 1) / hunkSize;
		constexpr std::size_t smallJobs = 4, largeJobs = 4;
		constexpr std::size_t totalJobs = smallJobs + largeJobs;
		using Payloads = std::array<std::string, patterns>;

		/** @brief Writes a compact CHD fixture and returns its expected hunk payloads. */
		static Payloads createFixture(const fs::path& input) {

			// An uncompressed CHD v5 map can reference the same stored hunk more
			// than once. Keep the fixture compact but vary data across the file,
			// including the worker boundary, batch boundaries and the final hunk.
			std::string fixture((firstDataBlock + patterns) * hunkSize, '\0');
			const auto bigEndian = [&](std::size_t pos, std::uint64_t value, std::size_t bytes) {
				for (std::size_t i = 0; i < bytes; ++i) {
					fixture[pos + bytes - i - 1] = static_cast<char>(value & 0xff);
					value >>= 8;
				}
			};
			fixture.replace(0, 8, "MComprHD");
			bigEndian(8, headerSize, 4);
			bigEndian(12, 5, 4);
			bigEndian(32, expectedSize, 8);
			bigEndian(40, headerSize, 8);
			bigEndian(56, hunkSize, 4);
			bigEndian(60, sectorSize, 4);
			for (std::size_t h = 0; h < hunks; ++h)
				bigEndian(headerSize + h * 4, firstDataBlock + h % patterns, 4);

			Payloads payloads;
			for (std::size_t h = 0; h < patterns; ++h) {
				auto& payload = payloads[h];
				payload.resize(hunkSize);
				for (std::size_t i = 0; i < hunkSize; ++i)
					payload[i] = static_cast<char>((0xa5 + h * 37 + i * 13 + i / sectorSize) & 0xff);
				fixture.replace((firstDataBlock + h) * hunkSize, hunkSize, payload);
			}
			writeFile(input, fixture);
			return payloads;

		}

		/** @brief Checks thread-budget boundaries, concurrent acquisition and reuse. */
		static void checkWorkerBudget() {

			static_assert(chdExtraWorkerSlots(1, 12) == 11);
			static_assert(chdExtraWorkerSlots(8, 12) == 4);
			static_assert(chdExtraWorkerSlots(11, 12) == 1);
			static_assert(chdExtraWorkerSlots(12, 12) == 0);
			static_assert(chdExtraWorkerSlots(1, 1) == 0);
			static_assert(chdExtraWorkerSlots(13, 12) == 0);
			// Simultaneous permit acquisition: only four of eight jobs can add a worker.
			ChdWorkerBudget sharedBudget(chdExtraWorkerSlots(8, 12));
			std::atomic<std::size_t> acquired{0};
			std::barrier allAttempted(8);
			{
				std::array<std::jthread, 8> contenders;
				for (auto& thread : contenders) {
					thread = std::jthread([&] {
						ChdWorkerBudget::Permit permit(&sharedBudget);
						if (permit) acquired.fetch_add(1, std::memory_order_relaxed);
						allAttempted.arrive_and_wait();
					});
				}
			}
			CHECK(acquired.load() == 4);
			// All slots must become available again after their permits leave scope.
			{
				ChdWorkerBudget::Permit a(&sharedBudget), b(&sharedBudget), c(&sharedBudget), d(&sharedBudget), e(&sharedBudget);
				CHECK(a && b && c && d && !e);
			}

		}

		/** @brief Checks extra-worker allocation for mixed-size batches. */
		static void checkMixedBudget() {

			// Mixed batch: four single-threaded jobs (small CHDs or other formats)
			// plus four large CHDs. All eight jobs reserve their primary worker.
			for (const auto& [poolSize, expectedExtra] : std::array<std::array<std::size_t, 2>, 3>{{
				{8, 0}, {10, 2}, {12, 4},
			}}) {
				ChdWorkerBudget mixedBudget(chdExtraWorkerSlots(totalJobs, poolSize));
				std::atomic<std::size_t> extra{0};
				std::barrier ready(static_cast<std::ptrdiff_t>(totalJobs));
				{
					std::array<std::jthread, totalJobs> jobs;
					for (std::size_t i = 0; i < jobs.size(); ++i) {
						jobs[i] = std::jthread([&, i] {
							// Only large CHDs request an extra slot; the other jobs
							// still count toward the batch's primary-worker budget.
							ChdWorkerBudget::Permit permit(i < smallJobs ? nullptr : &mixedBudget);
							if (permit) extra.fetch_add(1, std::memory_order_relaxed);
							ready.arrive_and_wait();
						});
					}
				}
				CHECK(extra.load() == expectedExtra);
				CHECK(totalJobs + extra.load() == poolSize);
			}

		}

		/** @brief Compares all ISO bytes, including the partial final hunk. */
		static void checkOutput(const fs::path& output, const Payloads& payloads) {

			// Check the entire ISO using only a single hunk buffer.
			std::ifstream in(output, std::ios::binary);
			CHECK(in.good());
			std::array<char, hunkSize> actual;
			for (std::size_t h = 0; h < hunks; ++h) {
				const auto bytes = std::min(hunkSize, expectedSize - h * hunkSize);
				CHECK(in.read(actual.data(), static_cast<std::streamsize>(bytes)));
				if (std::string_view(actual.data(), bytes) != std::string_view(payloads[h % patterns]).substr(0, bytes))
					throw std::runtime_error("large CHD output differs at hunk " + std::to_string(h));
			}
			CHECK(in.peek() == std::char_traits<char>::eof() && in.eof() && !in.bad());
			in.close();

		}

	} // namespace large_chd_fixture

	/** @brief Checks every output byte in both large-CHD conversion modes. */
	void largeChdConversion() {

		using namespace large_chd_fixture;
		TempDir tmp;
		const auto input = tmp.path / "large.chd";
		const auto output = tmp.path / "large.iso";
		const auto payloads = createFixture(input);
		checkWorkerBudget();
		checkMixedBudget();

		CHECK(calculateTotalBytesForConversions({input.string()}, false, false, true, false) == expectedSize);
		// Exercise both real conversion paths using the mixed batch's budgets.
		for (const std::size_t poolSize : {12u, 8u}) {
			ChdWorkerBudget budget(chdExtraWorkerSlots(totalJobs, poolSize));
			std::atomic<std::size_t> completed{0};
			CHECK(convertChdToIso(input.string(), output.string(), &completed, &budget));
			CHECK(completed.load() == expectedSize && fs::file_size(output) == expectedSize);
			ChdWorkerBudget::Permit returned(&budget);
			CHECK(static_cast<bool>(returned) == (poolSize == 12));

			checkOutput(output, payloads);
			CHECK(fs::remove(output));
		}

	}

	/** @brief Produces a deterministic payload that includes binary and nonuniform data. */
	static std::string repeatPayload(std::string_view pattern, std::size_t size) {

		std::string payload;
		payload.reserve(size);
		while (payload.size() < size) payload.append(pattern.substr(0, size - payload.size()));
		return payload;

	}

	/** @brief Exercises the three MDF sector layouts using independent expected payloads. */
	static void checkMdfFixtures(const fs::path& input, const fs::path& output) {

		constexpr std::string_view sync("\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00", 12);
		for (const auto& [sectorSize, offset, dataSize] : std::array<std::array<std::size_t, 3>, 3>{{
			{2352, 16, 2048}, {2448, 16, 2048}, {2448, 0, 2352},
		}}) {
			std::string fixture, expected;
			for (std::size_t i = 0; i < 20; ++i) {
				std::string sector(sectorSize, static_cast<char>(0xa5));
				std::string payload = repeatPayload(std::string("MDF\0\xff", 5) + std::to_string(i), dataSize);
				if (offset != 0) sector.replace(0, sync.size(), sync);
				sector.replace(offset, dataSize, payload);
				fixture += sector;
				expected += payload;
			}
			writeFile(input, fixture);
			std::atomic<std::size_t> completed{0};
			CHECK(calculateTotalBytesForConversions({input.string()}, true, false, false, false) == expected.size());
			CHECK(convertMdfToIso(input.string(), output.string(), &completed));
			CHECK(readFile(output) == expected && completed.load() == expected.size());
			// Ignore an incomplete trailing sector when estimating the total.
			const auto trailing = input.parent_path() / "trailing.mdf";
			writeFile(trailing, fixture + std::string(13, '\0'));
			CHECK(calculateTotalBytesForConversions({trailing.string()}, true, false, false, false) == expected.size());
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
		CHECK(calculateTotalBytesForConversions({input.string()}, true, false, false, false) == 0);
		// A sync header without the second required sync-pattern read is invalid.
		const auto truncated = input.parent_path() / "truncated.mdf";
		writeFile(truncated, sync);
		CHECK(calculateTotalBytesForConversions({truncated.string()}, true, false, false, false) == 0);
		CHECK(!convertMdfToIso(input.string(), output.string(), nullptr) && !fs::exists(output));

	}

	/** @brief Decodes embedded independent compressed test vectors. */
	static std::string fixtureHex(std::string_view hex) {

		const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
		std::string bytes;
		for (std::size_t i = 0; i < hex.size(); i += 2)
			bytes.push_back(static_cast<char>(digit(hex[i]) * 16 + digit(hex[i + 1])));
		return bytes;

	}

	/** @brief Writes little-endian fixture fields without relying on packed production structs. */
	static void fixtureLE(std::string& bytes, std::size_t offset, std::uint64_t value, std::size_t width) {

		for (std::size_t i = 0; i < width; ++i) {
			bytes[offset + i] = static_cast<char>(value & 0xff);
			value >>= 8;
		}

	}

	/** @brief Computes the fixture header CRC-32 independently of the converter. */
	static std::uint32_t daaFixtureHeaderCrc(std::string_view header) {

		std::uint32_t crc = 0xffffffffu;
		for (const unsigned char byte : header) {
			crc ^= byte;
			for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
		}
		return crc ^ 0xffffffffu;

	}

	/** @brief Writes a version-specific chunk index and appends its encoded data. */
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

	/** @brief Builds a single-volume DAA/GBI fixture with version-specific chunk indexes. */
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

	/** @brief Checks that multiple continuation volumes can be read across chunk boundaries. */
	static void checkDaaVolumes(const fs::path& directory, const fs::path& output,
	                            const std::string& fixture, const std::string& expected) {

		std::string volumeHeader(76, '\0');
		volumeHeader.replace(0, 7, "DAA VOL");
		fixtureLE(volumeHeader, 16, volumeHeader.size(), 4);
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
			CHECK(calculateTotalBytesForConversions({first.string()}, false, false, false, true) == expected.size());
			writeFile(second, volumeHeader + fixture.substr(firstEnd, secondEnd - firstEnd));
			writeFile(third, volumeHeader + fixture.substr(secondEnd));
			std::atomic<std::size_t> completed{0};
			CHECK(convertDaaToIso(first.string(), output.string(), &completed));
			CHECK(readFile(output) == expected && completed.load() == expected.size());
			fs::remove(output);
			fs::remove(third);
			completed = 0;
			CHECK(!convertDaaToIso(first.string(), output.string(), &completed));
			CHECK(!fs::exists(output));
		}

	}

	/** @brief Reads Linux's peak resident memory in KiB when procfs is available. */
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

	/** @brief Exercises truncated header-sized buffers and invalid DEFLATE references. */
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

	/** @brief Rejects malformed Huffman trees and truncated DEFLATE streams safely. */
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

	/** @brief Checks the compressed v1.10 index path with its padded decode buffer. */
	static void checkCompressedDaaIndex(const fs::path& input, const fs::path& output) {

		const std::string expected(16384, 'X');
		auto fixture = makeDaaFixture(true, false, {{expected, 1}}, expected.size());
		// Encode the two index bytes as a final stored DEFLATE block.
		fixture.insert(76, std::string("\x01\x02\x00\xfd\xff", 5));
		fixtureLE(fixture, 24, 83, 4);
		fixtureLE(fixture, 36, 0x104001, 4);
		fixtureLE(fixture, 57, 7, 4);
		fixtureLE(fixture, 48, fixture.size(), 8);
		fixtureLE(fixture, 72, daaFixtureHeaderCrc(std::string_view(fixture).substr(0, 72)), 4);
		writeFile(input, fixture);
		std::atomic<std::size_t> completed{0};
		CHECK(convertDaaToIso(input.string(), output.string(), &completed));
		CHECK(readFile(output) == expected && completed.load() == expected.size());
		fs::remove(output);

	}

	/** @brief Verifies that an oversized compressed index does not touch its unused pages. */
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

	/** @brief Checks DAA v1.00/v1.10 and GBI decoding against independent known payloads. */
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
			CHECK(calculateTotalBytesForConversions({archive.string()}, false, false, false, true) == expected.size());
			CHECK(convertDaaToIso(archive.string(), output.string(), &completed));
			CHECK(readFile(output) == expected && completed.load() == expected.size());
		};
		check(false, false, {{stored, 1}, {dynamicDeflate, 1}, {fixedDeflate, 1}}, raw + dynamic + tail);
		checkDaaVolumes(input.parent_path(), output,
		    makeDaaFixture(false, false, {{stored, 1}, {stored, 1}}, 2 * chunkSize), raw + raw);
		check(false, true, {{stored, 1}, {dynamicDeflate, 1}, {fixedDeflate, 1}}, raw + dynamic + tail);
		check(true, false, {{raw, 1}, {lzmaStream, 0}, {fixedDeflate, 1}}, raw + lzma + tail);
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
		CHECK(calculateTotalBytesForConversions({input.string()}, false, false, false, true) == 0);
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

	void conversion() {

		TempDir tmp;
		const auto input = (tmp.path / "image.img").string();
		const auto output = (tmp.path / "converted.iso").string();
		// Run before other converters raise the process-wide peak RSS.
		checkCompressedDaaIndexMemory(tmp.path / "large-index.daa", output);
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
		CHECK(calculateTotalBytesForConversions({input}, false, false, false, false) == first.size() + second.size());
		CHECK(convertCcdToIso(input, output, &completed));
		CHECK(read() == first + second && completed.load() == 4096);
		// The end marker stops conversion without writing subsequent sectors.
		std::string endMarker(2352, static_cast<char>(0xa5));
		endMarker[15] = static_cast<char>(0xe2);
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
		const auto payload = repeatPayload(std::string_view("NRG payload\0\xff", 13), 1024 * 1024 + 13);
		write(header + payload); completed = 0;
		const auto nrg = tmp.path / "image.nrg";
		writeFile(nrg, header + payload);
		CHECK(calculateTotalBytesForConversions({nrg.string()}, false, true, false, false) == payload.size());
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

		checkMdfFixtures(tmp.path / "image.mdf", output);
		checkDaaFixtures(tmp.path / "image.daa", output);
		fs::remove(output);
		checkDaaMalformedSizes(tmp.path / "malformed.daa", output);
		checkMalformedDaaDeflate(tmp.path / "malformed-deflate.daa", output);
		checkCompressedDaaIndex(tmp.path / "compressed-index.daa", output);

		const auto chd = tmp.path / "image.chd";
		// Check each supported extraction offset, including a partial final hunk.
		for (const auto& [sectorSize, offset] : std::array<std::pair<std::size_t, std::size_t>, 6>{{
			{2048, 0}, {2352, 16}, {2352, 24}, {2448, 0}, {2448, 16}, {2448, 24},
		}}) {
			checkChdFixture(chd, output, sectorSize, offset, 24, 24);
			checkChdFixture(chd, output, sectorSize, offset, 20, 20);
		}
		// Exercise an exact 1 MiB batch and multiple batches with a partial final hunk.
		checkChdFixture(chd, output, 2048, 0, 512, 512);
		checkChdFixture(chd, output, 2448, 24, 1029, 1029);
		// CHD CD tracks can have up to three alignment sectors inside logicalbytes.
		checkChdFixture(chd, output, 2448, 0, 20, 19, "CHT2",
		    "TRACK:1 TYPE:MODE1 SUBTYPE:NONE FRAMES:19 PREGAP:0 PGTYPE:MODE1 PGSUB:NONE POSTGAP:0");
		checkChdFixture(chd, output, 2448, 16, 20, 17, "CHTR",
		    "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:17");
		// Do not truncate ambiguous or inconsistent track metadata.
		checkChdFixture(chd, output, 2448, 0, 20, 20, "CHT2",
		    "TRACK:1 TYPE:MODE1 SUBTYPE:NONE FRAMES:19 PREGAP:1 PGTYPE:MODE1 PGSUB:NONE POSTGAP:0");
		checkChdFixture(chd, output, 2448, 0, 20, 20, "CHTR",
		    "TRACK:1 TYPE:MODE1 SUBTYPE:NONE FRAMES:16");
		fs::remove(output);
		completed = 0;
		std::atomic<bool> observedCancelChd{false};
		GlobalState::g_operationCancelled = true;
		const bool chdCancelled = convertChdToIso(chd.string(), output, &completed, nullptr, &observedCancelChd);
		GlobalState::g_operationCancelled = false;
		CHECK(observedCancelChd.load());
		CHECK(!chdCancelled && completed.load() == 0 && !fs::exists(output));
		writeFile(chd, "not a CHD");
		CHECK(calculateTotalBytesForConversions({chd.string()}, false, false, true, false) == 0);
		observedCancelChd = false;
		CHECK(!convertChdToIso(chd.string(), output, &completed, nullptr, &observedCancelChd));
		CHECK(!observedCancelChd.load() && completed.load() == 0 && !fs::exists(output));

	}

	/** @brief Checks estimator dispatch, sector rounding, and batch totals. */
	void conversionSizeEstimation() {

		TempDir tmp;
		const auto bin = (tmp.path / "raw.BIN").string();
		const auto img = (tmp.path / "raw.img").string();
		const auto ccd = (tmp.path / "raw.CcD").string();
		const auto nrg = (tmp.path / "image.NRG").string();
		const auto mdf = (tmp.path / "image.MDF").string();
		const auto daa = (tmp.path / "image.DAA").string();
		const auto gbi = (tmp.path / "image.GBI").string();
		const auto chd = (tmp.path / "missing.chd").string();
		const auto unknown = (tmp.path / "image.iso").string();
		const auto noExtension = (tmp.path / "image").string();

		writeFile(bin, std::string(2352 * 2 + 17, '\0'));
		writeFile(img, std::string(2352, '\0'));
		writeFile(ccd, std::string(2352 * 3, '\0'));
		writeFile(nrg, std::string(307200 + 12345, '\0'));
		// No CD sync pattern: 2448-byte sectors with 2352-byte payloads.
		writeFile(mdf, std::string(2448 * 2 + 17, '\0'));
		// Header-only estimates intentionally use the declared uncompressed size.
		writeFile(daa, makeDaaFixture(false, false, {}, 65536));
		writeFile(gbi, makeDaaFixture(true, true, {}, 32768));
		writeFile(unknown, std::string(2352, '\0'));
		writeFile(noExtension, std::string(2352, '\0'));

		const std::vector<std::string> files{bin, img, ccd, nrg, mdf, daa, gbi, chd, unknown, noExtension};
		CHECK(calculateTotalBytesForConversions({bin}, false, false, false, false) == 4096);
		CHECK(calculateTotalBytesForConversions({img}, false, false, false, false) == 2048);
		CHECK(calculateTotalBytesForConversions({ccd}, false, false, false, false) == 6144);
		CHECK(calculateTotalBytesForConversions(files, false, false, false, false) == 12288);
		CHECK(calculateTotalBytesForConversions(files, true, false, false, false) == 4704);
		CHECK(calculateTotalBytesForConversions(files, false, true, false, false) == 12345);
		CHECK(calculateTotalBytesForConversions(files, false, false, true, false) == 0);
		CHECK(calculateTotalBytesForConversions(files, false, false, false, true) == 98304);
		CHECK(calculateTotalBytesForConversions(files, true, true, true, true) == 4704 + 12345 + 98304);
		CHECK(calculateTotalBytesForConversions({}, true, true, true, true) == 0);
		CHECK(calculateTotalBytesForConversions({unknown, noExtension}, false, false, false, false) == 0);

		// Missing files with supported extensions must contribute nothing.
		for (const auto& extension : {"bin", "img", "ccd", "nrg", "mdf", "daa", "gbi", "chd"}) {
			const auto missing = (tmp.path / (std::string("missing.") + extension)).string();
			CHECK(calculateTotalBytesForConversions({missing}, false, false, false, false) == 0);
			CHECK(calculateTotalBytesForConversions({missing}, true, true, true, true) == 0);
		}

		// Boundary sizes must not underflow or count incomplete raw sectors.
		for (const std::size_t size : {0, 307199, 307200}) {
			writeFile(nrg, std::string(size, '\0'));
			CHECK(calculateTotalBytesForConversions({nrg}, false, true, false, false) == 0);
		}
		writeFile(nrg, std::string(307201, '\0'));
		CHECK(calculateTotalBytesForConversions({nrg}, false, true, false, false) == 1);
		for (const std::size_t size : {0, 2351}) {
			writeFile(bin, std::string(size, '\0'));
			CHECK(calculateTotalBytesForConversions({bin}, false, false, false, false) == 0);
		}
		writeFile(daa, "short DAA");
		CHECK(calculateTotalBytesForConversions({daa}, false, false, false, true) == 0);

	}

} // namespace isocmd_tests
