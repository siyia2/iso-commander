// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file imageFormat.cppm
 * @brief Supported disc image formats and filename matching rules.
 */

export module isocmd.backend.converters.shared.imageFormat;

import std;

export {
	/**
	 * @brief One conversion backend; aliases such as GBI and BWI share their backend.
	 */
	enum class ImageFormat { Ccd, Mdf, Nrg, Daa, Uif, B5i, Cdi, Pdi };

	/** @brief Associate one backend with its extension keys and display labels. */
	struct ImageFormatInfo {
		ImageFormat format;
		std::string_view key, alias, operation, label, extensions, menu;
	};

	/** Interactive order is intentionally different from CLI processing order. */
	inline constexpr ImageFormatInfo imageFormats[] = {
		{ImageFormat::Ccd, "bin", "img", "ccd2iso", "BIN/IMG", ".bin/.img", "CCD2ISO++"},
		{ImageFormat::Daa, "daa", "gbi", "daa2iso", "DAA/GBI", ".daa/.gbi", "DAA2ISO++"},
		{ImageFormat::Mdf, "mdf", "", "mdf2iso", "MDF", ".mdf", "MDF2ISO++"},
		{ImageFormat::Nrg, "nrg", "", "nrg2iso", "NRG", ".nrg", "NRG2ISO++"},
		{ImageFormat::Uif, "uif", "", "uif2iso", "UIF", ".uif", "UIF2ISO++"},
		{ImageFormat::B5i, "b5i", "bwi", "b5i2iso", "B5I/BWI", ".b5i/.bwi", "B5I2ISO++"},
		{ImageFormat::Cdi, "cdi", "", "cdi2iso", "CDI", ".cdi", "CDI2ISO++"},
		{ImageFormat::Pdi, "pdi", "", "pdi2iso", "PDI", ".pdi", "PDI2ISO++"}};

	/**
	 * @brief Find the format descriptor associated with a menu or cache key.
	 */
	inline const ImageFormatInfo* imageInfoForKey(std::string_view key) {
		for (const auto& info : imageFormats) {
			if (info.key == key) {
				return &info;
			}
		}
		return nullptr;
	}

	/**
	 * @brief Return the descriptor for the selected image format.
	 */
	inline const ImageFormatInfo& imageInfo(ImageFormat format) {
		for (const auto& info : imageFormats) {
			if (info.format == format) {
				return info;
			}
		}
		return imageFormats[0];
	}

	/**
	 * @brief Lowercase suffix without a dot.
	 */
	inline std::optional<ImageFormat> conversionFormat(std::string_view suffix) {
		if (!suffix.empty()) {
			for (const auto& info : imageFormats) {
				if (suffix == info.key || suffix == info.alias) {
					return info.format;
				}
			}
		}
		return std::nullopt;
	}

	/** @brief Normalize a three-byte extension into caller-owned storage. */
	inline std::string_view imageSuffixKey(std::string_view suffix, char (&key)[3]) {
		if (suffix.size() != sizeof(key)) {
			return {};
		}
		for (std::size_t i = 0; i < sizeof(key); ++i) {
			key[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(suffix[i])));
		}
		return {key, sizeof(key)};
	}

	/** @brief Resolve a source suffix without allocating a temporary string. */
	inline std::optional<ImageFormat> imageSuffixFormat(std::string_view suffix) {
		char key[3];
		return conversionFormat(imageSuffixKey(suffix, key));
	}
}
