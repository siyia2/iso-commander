// SPDX-License-Identifier: GPL-3.0-or-later
// Modified for ISO Commander; modified version dated 2026-11-30.
// ISO Commander port: GPL-3.0-or-later.
// The original GPL-2.0-or-later copyright and license notice below is retained for attribution.

/**
 * @file ccd2iso.cppm
 * @brief CloneCD sector structures and upstream attribution.
 */

export module isocmd.backend.converters.ccd2iso;

import std;

export {
	// Special thanks to the original authors of ccd2iso:

	// Danny Kurniawan and Kerry Harris (ccd2iso).

	// Note: The original code has been modernized and ported to C++.

	/***************************************************************************
	 *   Copyright (C) 2003 by Danny Kurniawan                                 *
	 *   danny_kurniawan@users.sourceforge.net                                 *
	 *                                                                         *
	 *   Contributors:                                                         *
	 *   - Kerry Harris <tomatoe-source@users.sourceforge.net>                 *
	 *                                                                         *
	 *   This program is free software; you can redistribute it and/or modify  *
	 *   it under the terms of the GNU General Public License as published by  *
	 *   the Free Software Foundation; either version 2 of the License, or     *
	 *   (at your option) any later version.                                   *
	 *                                                                         *
	 *   This program is distributed in the hope that it will be useful,       *
	 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
	 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
	 *   GNU General Public License for more details.                          *
	 *                                                                         *
	 *   You should have received a copy of the GNU General Public License     *
	 *   along with this program; if not, write to the                         *
	 *   Free Software Foundation, Inc.,                                       *
	 *   59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.             *
	 ***************************************************************************/

	inline constexpr std::size_t DATA_SIZE = 2048;

	/**
	 * @brief Raw CloneCD sector with a 16-byte header and an optional Mode 2 subheader.
	 */
	struct CcdSector {
		char bytes[2352];

		unsigned char mode() const { return static_cast<unsigned char>(bytes[15]); }

		/** @brief Reject Form 2 payloads and inconsistent duplicated XA subheaders. */
		bool xaFormOne() const {
			return !(bytes[18] & 0x20) && std::equal(bytes + 16, bytes + 20, bytes + 20);
		}

		/**
		 * @brief Locate the 2048-byte payload for a validated Mode 1 or Mode 2 sector.
		 */
		const char* payload() const { return bytes + (mode() == 1 ? 16 : 24); }
	};

	static_assert(sizeof(CcdSector) == 2352);
}
