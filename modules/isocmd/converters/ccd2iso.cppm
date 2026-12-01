// SPDX-License-Identifier: GPL-3.0-or-later
// Modified for ISO Commander; modified version dated 2026-11-30.
// ISO Commander port: GPL-3.0-or-later.
// The original GPL-2.0-or-later copyright and license notice below is retained for attribution.

export module isocmd.converters.ccd2iso;

import std;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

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

struct __attribute__((packed)) CcdSectheaderSyn {

	std::uint8_t data[12];

};

struct __attribute__((packed)) CcdSectheaderHeader {

	std::uint8_t sectaddr_min, sectaddr_sec, sectaddr_frac;
	std::uint8_t mode;

};

struct __attribute__((packed)) CcdSectheader {

	CcdSectheaderSyn syn;
	CcdSectheaderHeader header;

};

struct __attribute__((packed)) CcdSector {

	CcdSectheader sectheader;
	union {
		struct {
			std::uint8_t data[DATA_SIZE];
			std::uint8_t edc[4];
			std::uint8_t unused[8];
			std::uint8_t ecc[276];
		} mode1;
		struct {
			std::uint8_t sectsubheader[8];
			std::uint8_t data[DATA_SIZE];
			std::uint8_t edc[4];
			std::uint8_t ecc[276];
		} mode2;
	} content;

};

static_assert(sizeof(CcdSector) == 2352);

} // extern "C++"
