// SPDX-License-Identifier: GPL-3.0-or-later

/** @file descriptors.cppm
 * @brief Automatic companion track tables for single-file CD images.
 */
export module isocmd.backend.converters.shared.descriptors;

import std;

export namespace isocmd_descriptors {
	/** @brief Empty only when no companion exists. A rejected table estimates zero. */
	std::optional<std::size_t> estimate(const std::string& path);

	/** @brief Empty permits ordinary conversion. An invalid table fails without fallback. */
	std::optional<bool> convert(const std::string& path, const std::string& destination,
		std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled);
} // namespace isocmd_descriptors
