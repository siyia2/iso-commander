// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../common/testHarness.h"


namespace isocmd_tests {
	/**
	 * @brief Produces a deterministic payload that includes binary and nonuniform data.
	 */
	inline std::string repeatPayload(std::string_view pattern, std::size_t size) {
		std::string payload;
		payload.reserve(size);
		while (payload.size() < size) {
			payload.append(pattern.substr(0, size - payload.size()));
		}
		return payload;
	}

	/**
	 * @brief Decodes embedded independent compressed test vectors.
	 */
	inline std::string fixtureHex(std::string_view hex) {
		const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
		std::string bytes;
		for (std::size_t i = 0; i < hex.size(); i += 2) {
			bytes.push_back(static_cast<char>(digit(hex[i]) * 16 + digit(hex[i + 1])));
		}
		return bytes;
	}

	/**
	 * @brief Writes little-endian fixture fields without relying on packed production structs.
	 */
	inline void fixtureLE(std::string& bytes, std::size_t offset, std::uint64_t value, std::size_t width) {
		for (std::size_t i = 0; i < width; ++i) {
			bytes[offset + i] = static_cast<char>(value & 0xff);
			value >>= 8;
		}
	}

	/**
	 * Compressed bytes generated independently with Python's zlib and LZMA-alone
	 * encoders; no Python or compression library is needed at test time.
	 */
	/**
	 * @brief Standard sector synchronization bytes for the MDF fixture.
	 */
	inline constexpr std::string_view mdfSync("\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00", 12);

	/**
	 * @brief Data subchannel marker for the MDF fixture.
	 */
	inline constexpr std::string_view mdfDataSync("\x80\xc0\x80\x80\x80\x80\x80\xc0\x80\x80\x80\x80", 12);

	/**
	 * @brief Audio subchannel marker for the MDF fixture.
	 */
	inline constexpr std::string_view mdfAudioSync("\x80\x80\x80\x80\x80\x80\x80\xc0\x80\x80\x80\x80", 12);


	void checkLegacySectorFixtures(const fs::path& dir, const fs::path& output);
	void checkPdiFixtures(const fs::path& dir, const fs::path& output);
	void checkLegacyCdiFooter(const fs::path& dir, const fs::path& output);
	void checkLegacyVolumeLayouts(const fs::path& dir, const fs::path& output);
	void checkLegacyCdiVolumeBoundaries(const fs::path& dir, const fs::path& output);
	void checkLegacyDescriptors(const fs::path& dir, const fs::path& output);
	void checkConversionOutputNames(const fs::path& dir);
	void checkMdfFixtures(const fs::path& input, const fs::path& output);
	void checkMdfInvalidLayouts(const fs::path& input, const fs::path& output);
	void checkMdfIsoSignature(const fs::path& input, const fs::path& output);
	std::string makeNrgFixture(const std::string& payload, std::size_t offset, bool wide, bool dao);
	void checkSessions(const fs::path& dir, const fs::path& output);
	void checkNrgMetadata(const fs::path& input, const fs::path& output);
	void checkNrgLargeOffset(const fs::path& input, const fs::path& output);
	void checkNrgMalformed(const fs::path& input, const fs::path& output);
	std::string makeUifSingleBlock(const std::string& payload, unsigned version, unsigned count, unsigned type);
	std::string makeUifFixture(unsigned version, bool compressIndex);
	void checkUifFixtures(const fs::path& input, const fs::path& output);
	void checkUifFailures(const fs::path& input, const fs::path& output);
	void checkUifLayout(const fs::path& input, const fs::path& output);
	void checkUifExtended(const fs::path& input, const fs::path& output);
	void checkUifReuse(const fs::path& input, const fs::path& output);
	std::string makeDaaFixture(bool modern, bool gbi,
		const std::vector<std::pair<std::string, unsigned>>& chunks,
		std::size_t isoSize, bool invalidLzmaProperties = false);
	void checkDaaMalformedSizes(const fs::path& input, const fs::path& output);
	void checkMalformedDaaDeflate(const fs::path& input, const fs::path& output);
	void checkCompressedDaaIndex(const fs::path& input, const fs::path& output);
	void checkCompressedDaaIndexMemory(const fs::path& input, const fs::path& output);
	void checkDaaByteOrder();
	void checkDaaFixtures(const fs::path& input, const fs::path& output);
} // namespace isocmd_tests
