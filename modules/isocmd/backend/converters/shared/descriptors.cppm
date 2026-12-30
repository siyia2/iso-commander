// SPDX-License-Identifier: GPL-3.0-or-later

/** @file descriptors.cppm
 * @brief Automatic companion track tables for CD images.
 */
export module isocmd.backend.converters.shared.descriptors;

import std;

export namespace isocmd_descriptors {
	/** @brief Map a descriptor to the data suffix used for filtering and dispatch. */
	inline std::string_view imageKey(std::string_view ext) {
		constexpr std::pair<std::string_view, std::string_view> pairs[]{
			{"cue", "bin"}, {"ccd", "img"}, {"mds", "mdf"}, {"b5t", "b5i"}, {"bwt", "bwi"}};
		for (const auto& [table, image] : pairs) {
			if (ext == table) {
				return image;
			}
		}
		return {};
	}

	/** @brief Sibling image paths associated with a descriptor. */
	std::vector<std::string> members(const std::string& path);

	/** @brief Empty only when no companion exists. A rejected table estimates zero. */
	std::optional<std::size_t> estimate(const std::string& path);

	/** @brief Empty permits ordinary conversion. An invalid table fails without fallback. */
	std::optional<bool> convert(const std::string& path, const std::string& destination,
		std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled);
} // namespace isocmd_descriptors
