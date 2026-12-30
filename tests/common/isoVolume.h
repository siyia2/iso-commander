// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace isocmd_tests {
	/** @brief Minimal 24-sector ISO 9660 volume with absolute root and volume addresses. */
	inline std::string smallIsoVolume(unsigned start = 0) {
		std::string data(24 * 2048, '\0');
		const auto pvd = 16 * 2048;
		data.replace(pvd, 7, "\1CD001\1");
		data[pvd + 80] = data[pvd + 87] = static_cast<char>(start + 24);
		data[pvd + 129] = data[pvd + 130] = 8;
		std::string root(34, '\0');
		root[0] = 34;
		root[2] = root[9] = static_cast<char>(start + 20);
		root[11] = root[16] = 8;
		root[25] = 2;
		root[32] = 1;
		data.replace(pvd + 156, root.size(), root);
		data.replace(17 * 2048, 7, "\xff" "CD001\1");
		data.replace(20 * 2048, root.size(), root);
		return data;
	}
} // namespace isocmd_tests
