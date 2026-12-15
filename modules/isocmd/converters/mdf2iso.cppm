// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file mdf2iso.cppm
 * @brief MDF sector layouts and conversion interface.
 */
// Modified for ISO Commander; modified version dated 2026-11-30.
// ISO Commander port: GPL-3.0-or-later.
// The original GPL-2.0-or-later copyright and license notice below is retained for attribution.

export module isocmd.converters.mdf2iso;

import std;

export {

	// Special thanks to the original author of mdf2iso:

	// Salvatore Santagati (mdf2iso).

	// Note: The original code has been modernized and ported to C++.

	/*  $Id: mdf2iso.c, 22/05/05

	    Copyright (C) 2004,2005 Salvatore Santagati <salvatore.santagati@gmail.com>

	    This program is free software; you can redistribute it and/or modify
	    it under the terms of the GNU General Public License as published by
	    the Free Software Foundation; either version 2 of the License, or
	    (at your option) any later version.

	    This program is distributed in the hope that it will be useful,
	    but WITHOUT ANY WARRANTY; without even the implied warranty of
	    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	    GNU General Public License for more details.

	    You should have received a copy of the GNU General Public License
	    along with this program; if not, write to the
	    Free Software Foundation, Inc.,
	    59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
	 */

	/**
	 * @brief Stores the detected sector layout parameters of an MDF disc image.
	 *
	 * @struct MdfTypeInfo
	 *
	 * Contains the byte offsets and sizes required to extract user data from
	 * raw MDF sectors, including sector headers and trailing ECC/subchannel data.
	 */
	struct MdfTypeInfo {
		/**
		 * @brief Number of bytes to skip after the sector payload.
		 */
		std::size_t seek_ecc;

		/**
		 * @brief Total size of each raw sector in bytes.
		 */
		std::size_t sector_size;

		/**
		 * @brief Number of user-data bytes extracted per sector.
		 */
		std::size_t sector_data;

		/**
		 * @brief Number of header bytes to skip before the payload.
		 */
		std::size_t seek_head;

		/**
		 * @brief Initializes all sector layout parameters to zero.
		 */
		MdfTypeInfo()
			: seek_ecc(0),
			  sector_size(0),
			  sector_data(0),
			  seek_head(0) {}

		/**
		 * @brief Detects the MDF sector layout using CD-ROM and MDF subchannel signatures.
		 */
		bool determineMdfType(std::ifstream& mdfFile);
	};

	/**
	 * @brief Converts an MDF/MDS image pair into a plain ISO.
	 *
	 * @param cancelled Optional flag recording cancellation observed during conversion.
	 * @param mdfPath         Path to the source @c .mdf media file; the sibling
	 *                        @c .mds descriptor is located automatically.
	 * @param isoPath         Destination ISO path. The backend overwrites an existing file;
	 *                        @ref convertToISO skips such jobs beforehand.
	 * @param completedBytes  Optional atomic counter incremented by the number of
	 *                        bytes processed; may be @c nullptr.
	 *
	 * @return @c true on success; @c false on read error, descriptor mismatch, or
	 *         cancellation.
	 */
	bool convertMdfToIso(const std::string& mdfPath, const std::string& isoPath, std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled = nullptr);

}
