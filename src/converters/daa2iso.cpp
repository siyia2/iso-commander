// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file daa2iso.cpp
 * @brief DAA and GBI chunk decoding and ISO reconstruction.
 */
// Modified for ISO Commander; modified version dated 2026-12-01.
// ISO Commander port: GPL-3.0-or-later.
// The original GPL-2.0-or-later copyright and license notice below is retained for attribution.
// Shared decompression and its third-party notices are in decompression.cppm.

/*
 * daa2iso.cpp  –  Convert PowerISO DAA / gBurner GBI disk images to ISO
 *
 * Original reverse-engineering and algorithms by Luigi Auriemma (aluigi.org)
 *
 * C++ Linux port + Library API (no Windows dependencies) — 2026
 *
 * Enhancements:
 *  - Full 64-bit architecture support for files > 4GB (std::size_t/u64 migration)
 *  - Thread-safe refactor: all global/static state moved to per-instance
 *    context for concurrent processing.
 *  - Removed legacy Windows dependencies and password/encryption logic.
 *
 * License of this port: GPL-3.0-or-later (upstream: GPL-2.0-or-later).
 *
 */

/*
    Copyright 2007,2008,2009 Luigi Auriemma

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program; if not, write to the Free Software
    Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307 USA

    http://www.gnu.org/licenses/gpl-2.0.txt
 */

module isocmd.converters.daa2iso;

import std;
import isocmd.converters.shared.decompression;
import isocmd.core.cancellation;

namespace daa_codec = isocmd_decompression;

namespace {

	// ── Type aliases ───────────────────────────────────────────────────────────
	typedef std::uint8_t  u8;
	typedef std::uint16_t u16;
	typedef std::uint32_t u32;
	typedef std::uint64_t u64;

	// ── DAA image type constants ───────────────────────────────────────────────
	enum { TYPE_DAA, TYPE_GBI };

	/**
	 * @brief DAA per-chunk index entry (packed to 1 byte, no padding)
	 */
	#pragma pack(1)
	struct daa_data_t {
		std::uint8_t n1, n2, n3;
	};
	#pragma pack()

	/**
	 * @brief Swap byte order of a 32-bit integer if big-endian
	 */
	inline void swap32_if_be(std::uint32_t *n, int endian) {

		if (!endian) return;
		std::uint32_t t = *n;
		*n = ((t & 0xff000000u) >> 24) | ((t & 0x00ff0000u) >> 8)
		   | ((t & 0x0000ff00u) <<  8) | ((t & 0x000000ffu) << 24);

	}

	/**
	 * @brief Swap byte order of a 64-bit integer if big-endian
	 */
	inline void swap64_if_be(std::uint64_t *n, int endian) {

		if (!endian) return;
		std::uint64_t t = *n;
		*n = ((t & 0xff00000000000000ULL) >> 56)
		   | ((t & 0x00ff000000000000ULL) >> 40)
		   | ((t & 0x0000ff0000000000ULL) >> 24)
		   | ((t & 0x000000ff00000000ULL) >>  8)
		   | ((t & 0x00000000ff000000ULL) <<  8)
		   | ((t & 0x0000000000ff0000ULL) << 24)
		   | ((t & 0x000000000000ff00ULL) << 40)
		   | ((t & 0x00000000000000ffULL) << 56);

	}

} // namespace

/**
 * @brief Byte-swap all multi-byte fields of a daa_t header
 */
void swap_daa_if_be(daa_t *d, int endian) {

	if (!endian) return;
	swap32_if_be(&d->size_offset, 1);
	swap32_if_be(&d->version,     1);
	swap32_if_be(&d->data_offset, 1);
	swap32_if_be(&d->b1,          1);
	swap32_if_be(&d->b0,          1);
	swap32_if_be(&d->chunksize,   1);
	swap64_if_be(&d->isosize,     1);
	swap64_if_be(&d->daasize,     1);
	swap32_if_be(&d->crc,         1);

}

namespace fs = std::filesystem;

// ═══════════════════════════════════════════════════════════════════════════
//  DAA obfuscation functions
// ═══════════════════════════════════════════════════════════════════════════

/**
 * @brief Undo the gBurner index transformation using the checksum byte and buffer length.
 */
static void gburner_lame(u8 *data, int size, u8 crc8) {

	u8 d = size >> 2;
	for (int i = 0; i < size; i++) { data[i] -= crc8; data[i] ^= d; }

}

/**
 * @brief Decode the PowerISO index using the image size in sectors.
 */
static void poweriso_lame(u8 *data, int size, u64 isosize) {

	isosize /= 0x800;
	u8 a = (isosize >> 8) & 0xff;
	u8 c = isosize & 0xff;
	for (int i = 0; i < size; i++) { data[i] -= c; c += a; }

}

/**
 * @brief Reverse PowerISO's x86 branch address transformation in a decoded chunk.
 */
static void poweriso_is_shit(u8 *chunk, int chunksize) {

	static const u8 shit[8] = {0,1,2,2,3,3,3,3};
	static const u8 shiz[8] = {1,1,1,0,1,0,0,0};
	u32 num, e10 = (u32)-1, e20 = 5, e28 = 0, bp = 0;
	u8  tmp;
	for (int i = 0; (i+5) <= chunksize; i++) {
		if ((chunk[i] & 0xfe) != 0xe8) continue;
		if ((i - e10) <= 3) bp = (bp << ((i-e10-1)&0xff)) & 7;
		else bp = 0;
		if (bp) {
			tmp = chunk[i - shit[bp] + 4];
			if (!shiz[bp] || !tmp || (tmp == 0xff)) {
				bp = ((bp&3)<<1)|1; e10 = i; continue;
			}
		}
		e10 = i;
		if ((chunk[i+4] != 0) && (chunk[i+4] != 0xff)) { bp = ((bp&3)<<1)|1; continue; }
		num = ((u32)chunk[i+4]<<24)|((u32)chunk[i+3]<<16)|((u32)chunk[i+2]<<8)|chunk[i+1];
		for (;;) {
			if (!e28) num -= i + e20;
			else      num += i + e20;
			if (!bp) break;
			tmp = num >> (24-(shit[bp]<<3));
			if (tmp && (tmp != 0xff)) break;
			num ^= ((1u << (32-(shit[bp]<<3)))-1);
		}
		chunk[++i] = num;
		chunk[++i] = num >> 8;
		chunk[++i] = num >> 16;
		chunk[++i] = (u8)(~(((num>>24)&1)-1));
	}

}

// ═══════════════════════════════════════════════════════════════════════════
//  Bit-reader for v1.10 index table
//  powerisuxn is now passed by reference (stored in DaaContext) instead of
//  being a static global, making concurrent calls fully independent.
// ═══════════════════════════════════════════════════════════════════════════

static const u8 powerisux[] = "\x0A\x35\x2D\x3F\x08\x33\x09\x15";

/**
 * @brief Extract a packed DAA index field using the selected bit order.
 */
static unsigned daa2iso_read_bits(unsigned bits, const u8 *in, unsigned in_bits,
	unsigned lame, int lame_increase,
	int &powerisuxn) {

	unsigned seek_bits, rem, seek = 0, ret = 0;
	u32 mask = 0xffffffff;
	if (bits > 32) return 0;
	if (bits < 32) mask = (1u << bits) - 1;
	for (;;) {
		seek_bits = in_bits & 7;
		ret |= ((in[in_bits >> 3] >> seek_bits)) << seek;
		rem = 8 - seek_bits;
		if (rem >= bits) break;
		bits    -= rem;
		in_bits += rem;
		seek    += rem;
	}
	if (lame) {
		ret ^= ((powerisuxn ^ powerisux[powerisuxn & 7]) & 0xff) * 0x01010101u;
		if (lame_increase) powerisuxn++;
	}
	return ret & mask;

}

// ═══════════════════════════════════════════════════════════════════════════
//  Case-insensitive suffix check
// ═══════════════════════════════════════════════════════════════════════════

/**
 * @brief Check the volume filename for the expected extension.
 */
static bool find_ext(std::string_view filename, std::string_view ext) {

	if (filename.size() < ext.size()) return false;
	return std::ranges::equal(filename.substr(filename.size() - ext.size()), ext,
		[](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });

}

// ═══════════════════════════════════════════════════════════════════════════
//  Library context
//  TinfTables and powerisuxn are per-instance — no shared mutable state.
// ═══════════════════════════════════════════════════════════════════════════

// Decoder buffers are overwritten before use. Avoid touching all pages of a
// header-sized allocation just to discover that the archive is truncated.
struct DaaBuffer {
	std::unique_ptr<u8[]> storage;
	std::size_t capacity = 0;

	/**
	 * @brief Grow the chunk buffer as needed and clear its sixteen padding bytes.
	 */
	void prepare(unsigned size) {

		const auto required = static_cast<std::size_t>(size) + 16;
		if (capacity < required) {
			storage = std::make_unique_for_overwrite<u8[]>(required);
			capacity = required;
		}
		std::fill_n(storage.get() + size, 16, u8{0});

	}

	/**
	 * @brief Return the start of the reusable DAA chunk buffer.
	 */
	u8* data() const { return storage.get(); }
};

struct DaaContext {
	std::ifstream fdi;
	std::ofstream fdo;
	std::string outputPath;

	int         multi          = 0;
	int         multinum       = 0;
	std::optional<std::string> multi_filename;

	int         endian         = 0;
	int         daagbi         = TYPE_DAA;
	unsigned    swapped_btype[3] = {0, 1, 2};

	DaaBuffer in;
	DaaBuffer out_buf;

	daa_codec::CLzmaDec    lzma           = {};

	// Per-instance tinflate tables (was static globals — race condition fix)
	daa_codec::TinfTables  tinf           = {};

	// Per-instance bit-reader counter (was static global — race condition fix)
	int         powerisuxn     = 0;

	std::atomic<std::size_t> *completedBytes = nullptr;
	std::atomic<bool>* cancelled = nullptr;

};

struct DaaError {
	const char *msg;

	/**
	 * @brief Describe a decoding failure for the enclosing conversion handler.
	 */
	explicit DaaError(const char *m) : msg(m) {}
};

/**
 * @brief Opens and validates the next continuation volume using RAII.
 */
static std::ifstream ctx_next_volume(DaaContext &ctx) {

	if (!ctx.multi_filename || ctx.multinum == std::numeric_limits<int>::max())
		throw DaaError("invalid volume filename");
	std::string number = std::to_string(ctx.multinum);
	const std::size_t width = ctx.multi == 1 ? 3 : 2;
	if (number.size() < width) number.insert(0, width - number.size(), '0');
	const std::string filename = *ctx.multi_filename +
		(ctx.multi == 3 ? ".d" + number : number + ".daa");
	std::ifstream fd(filename, std::ios::binary);
	if (!fd) throw DaaError("cannot open next volume");

	daa_t daa;
	if (!fd.read(reinterpret_cast<char*>(&daa), sizeof(daa)))
		throw DaaError("volume header read error");
	swap_daa_if_be(&daa, ctx.endian);
	if (std::strncmp(reinterpret_cast<const char*>(daa.sign), "DAA VOL", 16) &&
		std::strncmp(reinterpret_cast<const char*>(daa.sign), "GBI VOL", 16))
		throw DaaError("wrong DAA VOL signature");
	if (!fd.seekg(daa.size_offset)) throw DaaError("seek on volume");
	++ctx.multinum;
	return fd;

}

/**
 * @brief Reads an exact byte count, advancing across continuation volumes if needed.
 */
static void ctx_read(DaaContext &ctx, void *data, unsigned size) {

	auto* dest = static_cast<char*>(data);
	while (size != 0) {
		ctx.fdi.read(dest, size);
		const auto len = static_cast<unsigned>(ctx.fdi.gcount());
		if (len == size) return;
		if (ctx.fdi.bad() || !ctx.multi) throw DaaError("incomplete input file");
		ctx.fdi = ctx_next_volume(ctx);
		dest += len;
		size -= len;
	}

}

/**
 * @brief Close and remove the incomplete image and report failure.
 */
static bool daa_fail(DaaContext &ctx) {

	if (ctx.fdo.is_open()) ctx.fdo.close();
	std::error_code ec;
	if (!ctx.outputPath.empty()) fs::remove(ctx.outputPath, ec);
	return false;

}

// ═══════════════════════════════════════════════════════════════════════════
//  Public API
// ═══════════════════════════════════════════════════════════════════════════

/**
 * @brief Validates the DAA file signature and version information.
 *
 * @param daa Reference to the header structure read from the file.
 * @param ctx Reference to the active DAA context.
 * @throws DaaError If the signature is unknown, a multi-volume file is selected, or the version is unsupported.
 */
static void validateDaaHeader(const daa_t &daa, DaaContext &ctx) {

	if (!std::strncmp((char*)daa.sign, "DAA", 16) || !std::strncmp((char*)daa.sign, "\xb8\xbd\xb6", 3))
		ctx.daagbi = TYPE_DAA;
	else if (!std::strncmp((char*)daa.sign, "GBI", 16))
		ctx.daagbi = TYPE_GBI;
	else {
		if (!std::strncmp((char*)daa.sign, "DAA VOL", 16) || !std::strncmp((char*)daa.sign, "GBI VOL", 16))
			throw DaaError("must choose the first DAA file, not a volume");
		throw DaaError("unknown DAA signature");
	}

	if ((daa.version != 0x100 && daa.version != 0x110) || daa.b1 != 1)
		throw DaaError("unsupported DAA version");

}

/**
 * @brief Configures the swapped bit type lookup array based on version parameters.
 *
 * @param ctx Reference to the active DAA context.
 * @param ver110_btype The compression bit type identifier from version 1.10 metadata.
 */
static void setupBtype(DaaContext &ctx, int ver110_btype) {

	switch (ver110_btype) {
		case 0: ctx.swapped_btype[0]=0; ctx.swapped_btype[1]=1; ctx.swapped_btype[2]=2; break;
		case 1: ctx.swapped_btype[0]=1; ctx.swapped_btype[1]=2; ctx.swapped_btype[2]=0; break;
		case 2: ctx.swapped_btype[0]=0; ctx.swapped_btype[1]=2; ctx.swapped_btype[2]=1; break;
		case 3: ctx.swapped_btype[0]=1; ctx.swapped_btype[1]=0; ctx.swapped_btype[2]=2; break;
	}

}

struct VersionLayout {
	u32 daas = 0;          // Total number of data chunks
	u32 daas_mem = 0;      // Memory size of the index table
	u32 bitsize = 0;       // Bit size configuration
	u32 bittype = 0;       // Bit type configuration
	u32 daa_dataz = 0;     // Compressed index table size if applicable
	int dolame = 0;        // Flag indicating if LAME filtering is active
	int dolzma = 0;        // Flag indicating if LZMA properties are active
	int dolamebits = 0;    // Flag indicating LZMA bit adjustments
	int lzma_filter = 0;   // LZMA filter flags
};

/**
 * @brief Sets up version-specific index layout and decoder properties.
 *
 * @param ctx Reference to the active DAA context.
 * @param daa Reference to the header structure.
 * @param out Output layout and filter configuration populated from the header.
 * @throws DaaError If the index layout or LZMA properties are invalid.
 */
static void setupVersionData(DaaContext &ctx, daa_t &daa, VersionLayout &out) {

	int ver110_btype = 0;

	if (daa.version == 0x100) {
		if (daa.data_offset < daa.size_offset) throw DaaError("invalid index offsets");
		out.daas_mem = daa.data_offset - daa.size_offset;
		out.daas = out.daas_mem / 3;
		setupBtype(ctx, ver110_btype);
		return;
	} else {
		u32 ver110_y = daa.chunksize;
		daa.data_offset &= 0xffffff;
		daa.chunksize = (daa.chunksize & 0xfff) << 14;

		out.bittype = daa.hdata[5] & 7;
		out.bitsize = daa.hdata[5] >> 3;
		if (out.bitsize) out.bitsize += 10;
		if (!out.bitsize) {
			u32 len = daa.chunksize;
			for (out.bitsize = 0; len > (unsigned)out.bittype; out.bitsize++, len >>= 1);
		}
		if (daa.data_offset < daa.size_offset) throw DaaError("invalid index offsets");
		out.daas_mem = daa.data_offset - daa.size_offset;

		u32 bits_per_entry = (u32)(out.bittype + out.bitsize);
		if (bits_per_entry == 0) throw DaaError("invalid header bits");
		out.daas = (u32)(((u64)out.daas_mem << 3) / bits_per_entry);

		if (ver110_y & 0x4000) {
			out.daas_mem += 0x10000;
			// The index size is little-endian, independently of host byte order.
			out.daa_dataz = static_cast<u32>(daa.hdata[1])
				| (static_cast<u32>(daa.hdata[2]) << 8)
				| (static_cast<u32>(daa.hdata[3]) << 16)
				| (static_cast<u32>(daa.hdata[4]) << 24);
		}

		out.dolamebits = (ver110_y & 0x20000) ? 1 : 0;
		out.dolame     = (ver110_y & 0x8000000) ? 1 : 0;
		out.dolzma     = (ver110_y & 0x100000) ? 1 : 0;

		ver110_btype = (ver110_y >> 0x17) & 3;
		if (ctx.daagbi == TYPE_GBI) ver110_btype ^= 1;

		if (out.dolzma) {
			out.lzma_filter = daa.hdata[6];
			if (daa_codec::LzmaDec_Allocate(&ctx.lzma, daa.hdata + 7, daa_codec::LZMA_PROPS_SIZE) != daa_codec::SZ_OK)
				throw DaaError("LZMA property allocation failed");
		}

		setupBtype(ctx, ver110_btype);
	}

}

/**
 * @brief Parses and validates metadata records prior to the primary data offset.
 *
 * @param ctx Reference to the active DAA context.
 * @param daa Reference to the header structure.
 * @throws DaaError If a password-protected DAA format is encountered or file seeking fails.
 */
static void processPreDataRecords(DaaContext &ctx, const daa_t &daa) {

	while (true) {
		const auto pos = ctx.fdi.tellg();
		if (pos == std::streampos(-1)) throw DaaError("tell on pre-data record");
		if (static_cast<u64>(pos) >= daa.size_offset) break;
		u32 rec_type, rec_len;
		ctx_read(ctx, &rec_type, 4); swap32_if_be(&rec_type, ctx.endian);
		ctx_read(ctx, &rec_len,  4); swap32_if_be(&rec_len,  ctx.endian);
		if (rec_type == 1) ctx.multi = 1;
		else if (rec_type == 3) throw DaaError("password-protected DAA not supported");
		if (rec_len < 8 || !ctx.fdi.seekg(rec_len - 8, std::ios::cur))
			throw DaaError("seek on pre-data record");
	}

}

/**
 * @brief Detects multi-part DAA files and configures corresponding file paths/naming handles.
 *
 * @param ctx Reference to the active DAA context.
 * @param inputFile Path string of the primary input file.
 * @param daa Reference to the header structure.
 */
static void setupMultiPartFiles(DaaContext &ctx, const std::string &inputFile, const daa_t &daa) {

	if (!ctx.fdi.seekg(0, std::ios::end)) throw DaaError("seek to end");
	const auto pos = ctx.fdi.tellg();
	if (pos == std::streampos(-1)) throw DaaError("tell at end");
	if (ctx.multi || static_cast<u64>(pos) != daa.daasize) {
		if (find_ext(inputFile, "001.daa")) {
			ctx.multi = 1; ctx.multinum = 2;
			ctx.multi_filename = inputFile.substr(0, inputFile.size() - 7);
		} else if (find_ext(inputFile, "01.daa")) {
			ctx.multi = 2; ctx.multinum = 2;
			ctx.multi_filename = inputFile.substr(0, inputFile.size() - 6);
		} else {
			ctx.multi = 3; ctx.multinum = 0;
			ctx.multi_filename = inputFile.substr(0, inputFile.find_last_of('.'));
		}
	}

}

/**
 * @brief Reads and uncompresses the image chunk index table from the file input stream.
 *
 * @param ctx Reference to the active DAA context.
 * @param daa_data Pointer to the data buffer to populate.
 * @param layout Version-specific index sizes, entry layout and filter configuration.
 * @throws DaaError If index table decompression fails.
 */
static void readAndDecompressIndexTable(DaaContext &ctx, void *daa_data, VersionLayout &layout) {

	if (layout.daa_dataz) {
		ctx.in.prepare(layout.daa_dataz);
		ctx_read(ctx, ctx.in.data(), layout.daa_dataz);
		std::size_t destLen = layout.daas_mem;
		if (daa_codec::tinf_uncompress(ctx.tinf, (u8*)daa_data, &destLen, ctx.in.data(), layout.daa_dataz, ctx.swapped_btype) != daa_codec::TINF_OK)
			throw DaaError("failed to decompress index table");
		// Scrambling filters still traverse the full declared extent. Otherwise
		// only initialize the padding immediately after the decoded index.
		const auto unused = layout.daas_mem - destLen;
		const auto padding = (ctx.daagbi == TYPE_GBI || layout.dolame)
			? unused : std::min<std::size_t>(unused, 16);
		std::fill_n(static_cast<u8*>(daa_data) + destLen, padding, u8{0});
		u32 bits_per_entry = (u32)(layout.bittype + layout.bitsize);
		layout.daas = (u32)(((u64)destLen << 3) / bits_per_entry);
	} else {
		ctx_read(ctx, daa_data, layout.daas_mem);
	}

}

/**
 * @brief Applies vendor-specific scrambling or scrambling filters (e.g., GBI/PowerISO Lame
 * modifications).
 *
 * @param ctx Reference to the active DAA context.
 * @param daa Reference to the header structure.
 * @param daa_data Pointer to the index data buffer.
 * @param daas_mem Size of the index data memory buffer.
 * @param dolame Flag specifying whether PowerISO Lame transformation is requested.
 */
static void applyLameFilters(DaaContext &ctx, const daa_t &daa, void *daa_data, u32 daas_mem, int dolame) {

	if (ctx.daagbi == TYPE_GBI) gburner_lame((u8*)daa_data, daas_mem, daa.crc & 0xff);
	if (dolame) poweriso_lame((u8*)daa_data, daas_mem, daa.isosize);

}

struct ChunkDecodeConfig {
	u32 version;
	u32 chunksize;
	u32 bitsize;
	u32 bittype;
	int dolamebits;
};

/**
 * @brief Decodes the length and compression type for a single chunk index entry.
 *
 * @details Reads either the legacy v1.00 three-byte layout or advances through
 *          the v1.10 bit-packed index stream using @p bitpos. Only v1.10
 *          entries with a decoded length at or above @p cfg.chunksize are
 *          marked as uncompressed (@c -1); v1.00 always uses INFLATE.
 *
 * @param[in]     daa_data   Pointer to the decoded chunk index table.
 * @param[in]     cfg        Format version, chunk size, and bit-reader settings.
 * @param[in]     chunk_idx  Zero-based index of the chunk being decoded.
 * @param[in,out] bitpos     Current bit offset in @p daa_data for v1.10 streams;
 *                           incremented by @p cfg.bitsize + @p cfg.bittype.
 * @param[in,out] powerisuxn Running bit-reader counter (lives in DaaContext).
 *                           Must be passed by reference so increments persist
 *                           across chunks when @p cfg.dolamebits is set.
 * @param[out]    out_len    Decoded chunk payload length in bytes.
 * @param[out]    out_ztype  Resolved chunk mode (@c -1 uncompressed, @c 0 LZMA,
 *                           @c 1 Inflate).
 */
static void decodeChunkEntry(const void *daa_data, const ChunkDecodeConfig &cfg,
	u32 chunk_idx, int &bitpos, int &powerisuxn,
	u32 &out_len, int &out_ztype)
{

	if (cfg.version == 0x100) {
		const auto *pdata = static_cast<const daa_data_t *>(daa_data);
		out_len = (static_cast<u32>(pdata[chunk_idx].n1) << 16) |
			pdata[chunk_idx].n2 |
			(static_cast<u32>(pdata[chunk_idx].n3) << 8);
		out_ztype = 1; // DAA v1.00 always uses INFLATE.
		return;
	}

	const auto *raw_bits = static_cast<const u8 *>(daa_data);
	out_len = daa2iso_read_bits(cfg.bitsize, raw_bits, bitpos,
		cfg.dolamebits, 0, powerisuxn);
	bitpos += static_cast<int>(cfg.bitsize);
	out_len += daa_codec::LZMA_PROPS_SIZE;

	out_ztype = static_cast<int>(
		daa2iso_read_bits(cfg.bittype, raw_bits, bitpos,
			cfg.dolamebits, 1, powerisuxn));
	bitpos += static_cast<int>(cfg.bittype);

	if (out_len >= cfg.chunksize) {
		out_ztype = -1;
	}

}

/**
 * @brief Decompresses a chunk or transfers raw buffer ownership to @c ctx.out_buf.
 *
 * @param[in,out] ctx         Active DAA decoding context and buffers.
 * @param[in]     chunksize   Configured uncompressed chunk size in bytes.
 * @param[in]     in_len      Byte length of compressed or raw data in @c ctx.in.
 * @param[in]     expected    Actual remaining ISO bytes for a short final chunk,
 *                            otherwise the full chunk size.
 * @param[in]     ztype       Chunk mode (@c -1 raw, @c 0 LZMA, @c 1 Inflate).
 * @param[in]     lzma_filter Non-zero to apply @c poweriso_is_shit after LZMA decode.
 *
 * @return Number of decoded bytes available in @c ctx.out_buf.
 *
 * @throws DaaError If @p ztype is unrecognized or decompression fails.
 */
static u32 decompressChunk(DaaContext &ctx, u32 chunksize, u32 in_len,
	u32 expected, int ztype, int lzma_filter)
{

	if (ztype == -1) {
		const u32 outlen = (in_len < chunksize) ? in_len : chunksize;
		// Raw data is already decoded; exchange storage and capacity together.
		std::swap(ctx.in, ctx.out_buf);
		return outlen;
	}

	if (ztype == 0) {
		daa_codec::LzmaDec_Init(&ctx.lzma);
		u32 outlen = daa_codec::lzma_decode_full(
			&ctx.lzma, ctx.in.data(), in_len, ctx.out_buf.data(), chunksize);
		// A short final stream may omit the end marker. Try its known size
		// only if full-chunk decoding failed, preserving padded chunks.
		if (outlen == 0 && expected != 0 && expected < chunksize) {
			daa_codec::LzmaDec_Init(&ctx.lzma);
			outlen = daa_codec::lzma_decode_full(
				&ctx.lzma, ctx.in.data(), in_len, ctx.out_buf.data(), expected);
		}
		if (outlen == 0) throw DaaError("LZMA decompression failed");
		if (lzma_filter) {
			poweriso_is_shit(ctx.out_buf.data(), static_cast<int>(outlen));
		}
		return outlen;
	}

	if (ztype == 1) {
		std::size_t destLen = chunksize;
		if (daa_codec::tinf_uncompress(ctx.tinf, ctx.out_buf.data(), &destLen, ctx.in.data(), in_len,
				ctx.swapped_btype) != daa_codec::TINF_OK) {
			throw DaaError("INFLATE decompression failed");
		}
		return static_cast<u32>(destLen);
	}

	throw DaaError("unknown compression type");

}

/**
 * @brief Validates chunk output size, writes it to the output stream, and updates totals.
 *
 * @details Clamps trailing bytes on the final chunk so total output does not
 *          exceed @p isosize, and requires exact @p chunksize output on all
 *          earlier chunks.
 *
 * @param[in,out] ctx         Active DAA context with output stream and progress counter.
 * @param[in]     outlen      Decompressed byte count available in @c ctx.out_buf.
 * @param[in]     is_last     @c true if processing the final chunk in the archive.
 * @param[in]     chunksize   Expected uncompressed chunk size for non-final chunks.
 * @param[in]     isosize     Expected total uncompressed ISO size in bytes.
 * @param[in,out] total_out   Running total of bytes written so far; incremented by
 *                            the actual byte count written.
 *
 * @throws DaaError If a non-final chunk does not match @p chunksize or writing fails.
 */
static void writeValidatedChunk(DaaContext &ctx, u32 outlen, bool is_last,
	u32 chunksize, u64 isosize, u64 &total_out)
{

	if (is_last) {
		if ((total_out + outlen) > isosize) {
			outlen = static_cast<u32>(isosize - total_out);
		}
	} else if (outlen != chunksize) {
		throw DaaError("chunk size mismatch");
	}

	if (!ctx.fdo.write(reinterpret_cast<const char*>(ctx.out_buf.data()), outlen)) {
		throw DaaError("write failed");
	}

	total_out += outlen;
	if (ctx.completedBytes) {
		ctx.completedBytes->fetch_add(outlen, std::memory_order_relaxed);
	}

}

/**
 * @brief Iterates over all disk chunks, performs decompression (LZMA, Inflate, or
 *        uncompressed), and writes the resulting data to the output stream.
 *
 * @details Processes each entry in the chunk index table using a
 *          @c ChunkDecodeConfig built from @p daa and the v1.10 bit parameters.
 *          Each chunk is decompressed according to its type and written to
 *          @p ctx.fdo. Progress is reported through @p ctx.completedBytes when
 *          non-null.
 *
 *          Cancellation is signalled by returning @c false rather than throwing,
 *          so that the caller can perform a silent bail-out without emitting an
 *          error banner to stderr. The caller retains ownership of the index buffer.
 *
 * @param ctx          Reference to the active DAA context (holds file handles,
 *                     output buffer, LZMA decoder, progress counter, etc.).
 * @param daa          Reference to the parsed DAA header structure.
 * @param daa_data     Non-owning pointer to the decoded chunk index table.
 * @param daas         Total number of chunks to process.
 * @param bitsize      Bit-width of the length field in the v1.10 index layout.
 * @param bittype      Bit-width of the compression-type field in the v1.10
 *                     index layout.
 * @param dolamebits   Flag selecting the alternate bit-extraction offset used by
 *                     certain PowerISO-produced archives.
 * @param lzma_filter  Flag indicating that the vendor-specific post-processing
 *                     filter (@c poweriso_is_shit) must be applied to
 *                     LZMA-decompressed output.
 *
 * @return @c true if every chunk was processed and the total output size matched
 *         @c daa.isosize.
 * @return @c false if the global cancellation flag was observed before the loop
 *         completed; no error message was emitted.
 *
 * @throws DaaError If a chunk length exceeds the hard limit, an unknown
 *         compression type is encountered, decompression fails, a non-final
 *         chunk does not match the expected chunk size, a write fails, or the
 *         final output size does not match @c daa.isosize.
 */
static bool processAllChunks(DaaContext &ctx, const daa_t &daa, void *daa_data,
	u32 daas, u32 bitsize, u32 bittype,
	int dolamebits, int lzma_filter)
{

	const ChunkDecodeConfig decode_cfg {
		daa.version,
		daa.chunksize,
		bitsize,
		bittype,
		dolamebits,
	};

	u64 tot = 0;
	const u32 last_chunk = daas - 1;
	int bitpos = 0;

	for (u32 i = 0; i < daas; i++) {
		if (GlobalState::observeCancellation(ctx.cancelled)) {
			return false;  // silent cancel, no exception
		}

		u32 len = 0;
		int ztype = 1;
		decodeChunkEntry(daa_data, decode_cfg, i, bitpos, ctx.powerisuxn, len, ztype);

		if (len > 0x1000000) throw DaaError("excessive chunk length");

		ctx.in.prepare(len);
		ctx_read(ctx, ctx.in.data(), len);
		ctx.out_buf.prepare(daa.chunksize);

		const u32 expected = (i == last_chunk && tot < daa.isosize)
			? static_cast<u32>(std::min<u64>(daa.chunksize, daa.isosize - tot))
			: daa.chunksize;
		const u32 outlen = decompressChunk(ctx, daa.chunksize, len, expected, ztype, lzma_filter);
		writeValidatedChunk(ctx, outlen, i == last_chunk, daa.chunksize,
			daa.isosize, tot);
	}

	if (tot != daa.isosize) throw DaaError("output size mismatch");
	return true;

}

/**
 * @brief Converts a DAA/GBI archive image file into a raw ISO image.
 *
 * @details Opens @p inputFile for reading and @p outputFile for writing,
 *          validates the DAA/GBI header and version, decodes the chunk index
 *          table (decompressing it if the v1.10 header indicates a compressed
 *          index), applies any vendor-specific index scrambling filters, and
 *          then decompresses every chunk to produce the reconstructed ISO image.
 *
 *          Cancellation is handled silently: if the global cancellation flag is
 *          observed, the function returns @c false via @c daa_fail without
 *          writing an error banner to stderr, preserving the terminal state of
 *          any progress renderer driven by @p completedBytes.
 *
 * - @p inputFile       Path to the source DAA (or GBI) file. Multi-part
 *                        archives must be opened via their first volume.
 * - @p outputFile      Path to the destination ISO file. Truncated if it
 *                        already exists.
 * - @p completedBytes  Optional pointer to an atomic counter that is
 *                        incremented by the number of output bytes produced
 *                        after each chunk. May be @c nullptr if progress
 *                        reporting is not required.
 *
 * @return @c true if the conversion completed successfully and the output size
 *         matched @c daa.isosize.
 * @return @c false if the input could not be opened, the output could not be
 *         created, the operation was cancelled, or a recoverable error was
 *         reported through the @c DaaError handler.
 *
 * @note Decoder and allocation failures after opening the output are handled
 *       via @c daa_fail before returning @c false.
 */
bool convertDaaToIso(const std::string &inputFile,
	const std::string &outputFile,
	std::atomic<std::size_t> *completedBytes, std::atomic<bool>* cancelled)
{

	if (GlobalState::observeCancellation(cancelled)) return false;

	DaaContext ctx;
	ctx.outputPath     = outputFile;
	ctx.completedBytes = completedBytes;
	ctx.cancelled = cancelled;

	ctx.powerisuxn = 0;
	daa_codec::tinf_init(ctx.tinf);

	{ int e = 1; ctx.endian = (*(char*)&e) ? 0 : 1; }

	ctx.fdi.open(inputFile, std::ios::binary);
	if (!ctx.fdi) return false;

	ctx.fdo.open(outputFile, std::ios::binary | std::ios::trunc);
	if (!ctx.fdo) return false;

	try {
		daa_t daa;
		ctx_read(ctx, &daa, sizeof(daa));
		swap_daa_if_be(&daa, ctx.endian);

		validateDaaHeader(daa, ctx);

		daa_codec::LzmaDec_Construct(&ctx.lzma);

		VersionLayout layout;
		setupVersionData(ctx, daa, layout);

		processPreDataRecords(ctx, daa);
		setupMultiPartFiles(ctx, inputFile, daa);
		// setupMultiPartFiles leaves the stream at EOF. Only enforce the
		// physical extent for single-volume reads; split archives may span files.
		const auto end = ctx.fdi.tellg();
		const u64 indexBytes = layout.daa_dataz ? layout.daa_dataz : layout.daas_mem;
		if (!ctx.multi && (end == std::streampos(-1) ||
			static_cast<u64>(end) < static_cast<u64>(daa.size_offset) + indexBytes)) {
			throw DaaError("incomplete index table");
		}
		DaaBuffer indexBuffer;
		indexBuffer.prepare(layout.daas_mem);
		void *daa_data = indexBuffer.data();

		if (!ctx.fdi.seekg(daa.size_offset)) throw DaaError("seek to size_offset");

		readAndDecompressIndexTable(ctx, daa_data, layout);
		applyLameFilters(ctx, daa, daa_data, layout.daas_mem, layout.dolame);

		if (!ctx.fdi.seekg(daa.data_offset)) throw DaaError("seek to data_offset");

		// Cancellation returns false silently; indexBuffer releases the table
		// on every exit path, including exceptions.
		if (!processAllChunks(ctx, daa, daa_data, layout.daas, layout.bitsize,
				layout.bittype, layout.dolamebits, layout.lzma_filter)) {
			return daa_fail(ctx);
		}

		ctx.fdo.close();
		if (ctx.fdo.fail()) return daa_fail(ctx);
		return true;

	} catch (const DaaError&) {
		return daa_fail(ctx);
	} catch (const std::exception&) {
		return daa_fail(ctx);
	}

}
