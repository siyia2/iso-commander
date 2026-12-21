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
import isocmd.converters.shared.outputGuard;
import isocmd.converters.decoding.decompression;
import isocmd.infra.cancellation;

namespace daa_codec = isocmd_decompression;

namespace {

	// ── Type aliases ───────────────────────────────────────────────────────────
	typedef std::uint8_t  u8;
	typedef std::uint32_t u32;
	typedef std::uint64_t u64;

	// ── DAA image type constants ───────────────────────────────────────────────
	enum { TYPE_DAA, TYPE_GBI };

} // namespace

/**
 * @brief Byte-swap all multi-byte fields of a daa_t header
 */
void swap_daa_if_be(daa_t *d, int endian) {

	if (!endian) return;
	d->size_offset = __builtin_bswap32(d->size_offset);
	d->version = __builtin_bswap32(d->version);
	d->data_offset = __builtin_bswap32(d->data_offset);
	d->b1 = __builtin_bswap32(d->b1);
	d->b0 = __builtin_bswap32(d->b0);
	d->chunksize = __builtin_bswap32(d->chunksize);
	d->isosize = __builtin_bswap64(d->isosize);
	d->daasize = __builtin_bswap64(d->daasize);
	d->crc = __builtin_bswap32(d->crc);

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

static const u8 powerisux[] = "\x0A\x35\x2D\x3F\x08\x33\x09\x15";

/**
 * @brief Extract a packed DAA index field using the selected bit order.
 */
static unsigned daa2iso_read_bits(unsigned bits, const u8 *in, unsigned in_bits,
	unsigned lame, u32 index) {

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
		ret ^= ((index ^ powerisux[index & 7]) & 0xff) * 0x01010101u;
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
//  TinfTables are per-instance — no shared mutable state.
// ═══════════════════════════════════════════════════════════════════════════

// Decoder buffers are overwritten before use. Avoid touching all pages of a
// header-sized allocation just to discover that the archive is truncated.
struct DaaBuffer {
	std::unique_ptr<u8[]> storage;
	std::size_t capacity = 0;

	/**
	 * @brief Grow the chunk buffer as needed and clear its sixteen padding bytes.
	 */
	bool prepare(unsigned size) {

		if (size > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) - 16) return false;
		const auto required = static_cast<std::size_t>(size) + 16;
		if (capacity < required) {
			auto next = std::unique_ptr<u8[]>(new (std::nothrow) u8[required]);
			if (!next) return false;
			storage = std::move(next);
			capacity = required;
		}
		std::fill_n(storage.get() + size, 16, u8{0});
		return true;

	}

	/**
	 * @brief Return the start of the reusable DAA chunk buffer.
	 */
	u8* data() const { return storage.get(); }
};

struct DaaContext {
	// Keep both buffers alive until the streams have been destroyed.
	static constexpr std::size_t streamSize = 8192;
	std::unique_ptr<char[]> buffers;
	std::ifstream fdi;
	std::ofstream fdo;

	int         multi          = 0;
	int         multinum       = 0;
	// Room for an int volume number, ".daa" and the terminating null.
	static constexpr std::size_t suffixCapacity = std::numeric_limits<int>::digits10 + 6;
	std::unique_ptr<char[]> volumePath;
	std::size_t prefixLength = 0;

	int         daagbi         = TYPE_DAA;
	unsigned    swapped_btype[3] = {0, 1, 2};

	DaaBuffer in;
	DaaBuffer out_buf;

	daa_codec::CLzmaDec    lzma           = {};

	// Per-instance tinflate tables (was static globals — race condition fix)
	daa_codec::TinfTables  tinf           = {};

	// Per-instance bit-reader counter (was static global — race condition fix)

	std::atomic<std::size_t> *completedBytes = nullptr;
	std::atomic<bool>* cancelled = nullptr;

};

static bool writeVolumeSuffix(const DaaContext& ctx) {
	// Write .d00, 002.daa or 02.daa directly into the reserved suffix.
	// The field width is a minimum, so later volumes may use more digits.
	char* suffix = ctx.volumePath.get() + ctx.prefixLength;
	char* const end = suffix + DaaContext::suffixCapacity;
	if (ctx.multi == 3) {
		*suffix++ = '.';
		*suffix++ = 'd';
	}
	if (ctx.multi == 1 && ctx.multinum < 100) *suffix++ = '0';
	if (ctx.multinum < 10) *suffix++ = '0';
	const auto [next, error] = std::to_chars(suffix, end - (ctx.multi == 3 ? 1 : sizeof(".daa")), ctx.multinum);
	if (error != std::errc{}) return false;
	if (ctx.multi == 3) *next = '\0';
	else std::memcpy(next, ".daa", sizeof(".daa"));

	return true;
}

/**
 * @brief Opens and validates the next continuation volume using RAII.
 */
static bool ctx_next_volume(DaaContext &ctx) {

	if (!ctx.volumePath || ctx.multinum == std::numeric_limits<int>::max())
		return false;
	if (!writeVolumeSuffix(ctx)) return false;
	// Reuse the input buffer when switching volumes, even after a short read.
	auto& fd = ctx.fdi;
	fd.clear();
	fd.close();
	if (!fd) return false;
	fd.rdbuf()->pubsetbuf(ctx.buffers.get(), DaaContext::streamSize);
	fd.open(ctx.volumePath.get(), std::ios::binary);
	if (!fd) return false;

	daa_t daa;
	if (!fd.read(reinterpret_cast<char*>(&daa), sizeof(daa)))
		return false;
	swap_daa_if_be(&daa, std::endian::native == std::endian::big);
	if (std::strncmp(reinterpret_cast<const char*>(daa.sign), "DAA VOL", 16) &&
		std::strncmp(reinterpret_cast<const char*>(daa.sign), "GBI VOL", 16))
		return false;
	if (!fd.seekg(daa.size_offset)) return false;
	++ctx.multinum;
	return true;

}

/**
 * @brief Reads an exact byte count, advancing across continuation volumes if needed.
 */
static bool ctx_read(DaaContext &ctx, void *data, unsigned size) {

	auto* dest = static_cast<char*>(data);
	while (!ctx.fdi.read(dest, size)) {
		const auto len = static_cast<unsigned>(ctx.fdi.gcount());
		if (ctx.fdi.bad() || !ctx.multi) return false;
		if (!ctx_next_volume(ctx)) return false;
		dest += len;
		size -= len;
	}
	return true;

}

/**
 * @brief Validates the DAA file signature and version information.
 *
 * @param daa Reference to the header structure read from the file.
 * @param ctx Reference to the active DAA context.
 * @return Failure if the signature is unknown, a multi-volume file is selected, or the version is unsupported.
 */
static bool validateDaaHeader(const daa_t &daa, DaaContext &ctx) {

	if (!std::strncmp((char*)daa.sign, "DAA", 16) || !std::strncmp((char*)daa.sign, "\xb8\xbd\xb6", 3))
		ctx.daagbi = TYPE_DAA;
	else if (!std::strncmp((char*)daa.sign, "GBI", 16))
		ctx.daagbi = TYPE_GBI;
	else
		return false;

	return (daa.version == 0x100 || daa.version == 0x110) && daa.b1 == 1;

}

struct VersionLayout {
	u32 daas = 0;          // Total number of data chunks
	u32 daas_mem = 0;      // Memory size of the index table
	u32 bitsize = 0;       // Bit size configuration
	u32 bittype = 0;       // Bit type configuration
	u32 daa_dataz = 0;     // Compressed index table size if applicable
	int dolame = 0;        // Flag indicating if LAME filtering is active
	int dolamebits = 0;    // Flag indicating LZMA bit adjustments
	int lzma_filter = 0;   // LZMA filter flags
};

/**
 * @brief Sets up version-specific index layout and decoder properties.
 *
 * @param ctx Reference to the active DAA context.
 * @param daa Reference to the header structure.
 * @param out Output layout and filter configuration populated from the header.
 * @return Failure if the index layout or LZMA properties are invalid.
 */
static bool setupVersionData(DaaContext &ctx, daa_t &daa, VersionLayout &out) {

	static constexpr unsigned blockTypes[][3] = {
		{0, 1, 2}, {1, 2, 0}, {0, 2, 1}, {1, 0, 2}
	};

	if (daa.version == 0x100) {
		if (daa.data_offset < daa.size_offset) return false;
		out.daas_mem = daa.data_offset - daa.size_offset;
		out.daas = out.daas_mem / 3;
		return true;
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
		if (daa.data_offset < daa.size_offset) return false;
		out.daas_mem = daa.data_offset - daa.size_offset;

		u32 bits_per_entry = (u32)(out.bittype + out.bitsize);
		if (bits_per_entry == 0) return false;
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

		auto ver110_btype = (ver110_y >> 0x17) & 3;
		if (ctx.daagbi == TYPE_GBI) ver110_btype ^= 1;

		if (ver110_y & 0x100000) {
			out.lzma_filter = daa.hdata[6];
			if (daa_codec::LzmaDec_Allocate(&ctx.lzma, daa.hdata + 7, daa_codec::LZMA_PROPS_SIZE) != daa_codec::SZ_OK)
				return false;
		}

		std::ranges::copy(blockTypes[ver110_btype], ctx.swapped_btype);
	}
	return true;

}

/**
 * @brief Read a little-endian record header and skip its payload.
 */
static bool skipRecord(DaaContext& ctx) {
	u32 fields[2];
	if (!ctx_read(ctx, fields, sizeof fields)) return false;
	if constexpr (std::endian::native == std::endian::big)
		for (auto& field : fields) field = __builtin_bswap32(field);
	const auto [type, length] = fields;
	if (type == 1) ctx.multi = 1;
	if (type == 3 || length < sizeof fields) return false;
	return bool(ctx.fdi.seekg(length - sizeof fields, std::ios::cur));
}

/**
 * @brief Parses and validates metadata records prior to the primary data offset.
 *
 * @param ctx Reference to the active DAA context.
 * @param daa Reference to the header structure.
 * @return Failure if a password-protected DAA format is encountered or file seeking fails.
 */
static bool processPreDataRecords(DaaContext &ctx, const daa_t &daa) {

	while (true) {
		const auto pos = ctx.fdi.tellg();
		if (pos == std::streampos(-1)) return false;
		if (static_cast<u64>(pos) >= daa.size_offset) break;
		if (!skipRecord(ctx)) return false;
	}
	return true;

}

/**
 * @brief Detects multi-part DAA files and configures corresponding file paths/naming handles.
 *
 * @param ctx Reference to the active DAA context.
 * @param inputFile Path string of the primary input file.
 * @param daa Reference to the header structure.
 */
static bool setupMultiPartFiles(DaaContext &ctx, const std::string &inputFile, const daa_t &daa) {

	if (!ctx.fdi.seekg(0, std::ios::end)) return false;
	const auto pos = ctx.fdi.tellg();
	if (pos == std::streampos(-1)) return false;
	if (!ctx.multi && static_cast<u64>(pos) == daa.daasize) return true;

	std::string_view prefix = inputFile;
	if (find_ext(prefix, "001.daa")) {
		ctx.multi = 1; ctx.multinum = 2;
		prefix.remove_suffix(7);
	} else if (find_ext(prefix, "01.daa")) {
		ctx.multi = 2; ctx.multinum = 2;
		prefix.remove_suffix(6);
	} else {
		ctx.multi = 3; ctx.multinum = 0;
		prefix = prefix.substr(0, prefix.rfind('.'));
	}
	if (prefix.size() > std::numeric_limits<std::ptrdiff_t>::max() - DaaContext::suffixCapacity)
		return false;
	ctx.volumePath.reset(new (std::nothrow) char[prefix.size() + DaaContext::suffixCapacity]);
	if (!ctx.volumePath) return false;
	ctx.prefixLength = prefix.size();
	prefix.copy(ctx.volumePath.get(), prefix.size());
	return true;

}

static void finishIndex(const DaaContext& ctx, u8* data, VersionLayout& layout, std::size_t length) {
	// Scrambling reads the full declared extent. Other filters only need the padding.
	const auto unused = layout.daas_mem - length;
	const auto padding = (ctx.daagbi == TYPE_GBI || layout.dolame)
		? unused : std::min<std::size_t>(unused, 16);
	std::fill_n(data + length, padding, u8{0});
	const auto bits = layout.bittype + layout.bitsize;
	layout.daas = static_cast<u32>((static_cast<u64>(length) << 3) / bits);
}

/**
 * @brief Reads and uncompresses the image chunk index table from the file input stream.
 *
 * @param ctx Reference to the active DAA context.
 * @param daa_data Pointer to the data buffer to populate.
 * @param layout Version-specific index sizes, entry layout and filter configuration.
 * @return Failure if index table decompression fails.
 */
static bool readAndDecompressIndexTable(DaaContext &ctx, void *daa_data, VersionLayout &layout) {

	if (!layout.daa_dataz) return ctx_read(ctx, daa_data, layout.daas_mem);
	if (!ctx.in.prepare(layout.daa_dataz)) return false;
	if (!ctx_read(ctx, ctx.in.data(), layout.daa_dataz)) return false;
	std::size_t destLen = layout.daas_mem;
	if (daa_codec::tinf_uncompress(ctx.tinf, (u8*)daa_data, &destLen, ctx.in.data(), layout.daa_dataz, ctx.swapped_btype) != daa_codec::TINF_OK)
		return false;
	finishIndex(ctx, static_cast<u8*>(daa_data), layout, destLen);
	return true;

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

/**
 * @brief Decode the length and codec at an index without mutable bit-reader state.
 * Both v1.10 fields use the same per-chunk obfuscation key.
 */
static std::pair<u32, int> decodeChunkEntry(const u8* data, const daa_t& header,
	const VersionLayout& layout, u32 index) {

	if (header.version == 0x100) {
		const auto* entry = data + 3 * index;
		const u32 length = (u32(entry[0]) << 16) | (u32(entry[2]) << 8) | entry[1];
		return {length, 1};
	}

	const u32 offset = index * (layout.bitsize + layout.bittype);
	const auto length = daa2iso_read_bits(layout.bitsize, data, offset, layout.dolamebits, index)
		+ daa_codec::LZMA_PROPS_SIZE;
	if (length >= header.chunksize) return {length, -1};
	const auto type = daa2iso_read_bits(layout.bittype, data, offset + layout.bitsize, layout.dolamebits, index);
	return {length, static_cast<int>(type)};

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
 * @param[in]     lzma_filter Non-zero to apply the shared x86 BCJ filter after LZMA decode.
 *
 * @return Number of decoded bytes available in @c ctx.out_buf.
 *
 * @return Failure if @p ztype is unrecognized or decompression fails.
 */
static std::optional<u32> decompressChunk(DaaContext &ctx, u32 chunksize, u32 in_len,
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
		if (outlen == 0) return std::nullopt;
		if (lzma_filter) {
			daa_codec::decodeX86Bcj({ctx.out_buf.data(), outlen});
		}
		return outlen;
	}

	if (ztype == 1) {
		std::size_t destLen = chunksize;
		if (daa_codec::tinf_uncompress(ctx.tinf, ctx.out_buf.data(), &destLen, ctx.in.data(), in_len,
				ctx.swapped_btype) != daa_codec::TINF_OK) {
			return std::nullopt;
		}
		return static_cast<u32>(destLen);
	}

	return std::nullopt;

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
 * @return Failure if a non-final chunk does not match @p chunksize or writing fails.
 */
static bool writeValidatedChunk(DaaContext &ctx, u32 outlen, bool is_last,
	u32 chunksize, u64 isosize, u64 &total_out)
{

	if (is_last) {
		if ((total_out + outlen) > isosize) {
			outlen = static_cast<u32>(isosize - total_out);
		}
	} else if (outlen != chunksize) {
		return false;
	}

	if (!ctx.fdo.write(reinterpret_cast<const char*>(ctx.out_buf.data()), outlen)) {
		return false;
	}

	total_out += outlen;
	if (ctx.completedBytes) {
		ctx.completedBytes->fetch_add(outlen, std::memory_order_relaxed);
	}
	return true;

}

static u32 expectedChunkSize(const daa_t& daa, u64 written, bool last) {
	if (!last || written >= daa.isosize) return daa.chunksize;
	return static_cast<u32>(std::min<u64>(daa.chunksize, daa.isosize - written));
}

static bool readChunk(DaaContext& ctx, u32 len) {
	if (len > 0x1000000) return false;
	if (!ctx.in.prepare(len)) return false;
	return ctx_read(ctx, ctx.in.data(), len);
}

/**
 * @brief Decode and validate the indexed chunks, stopping on observed cancellation.
 */
static bool processAllChunks(DaaContext &ctx, const daa_t &daa, const u8* data,
	const VersionLayout& layout) {

	u64 tot = 0;
	const u32 last_chunk = layout.daas - 1;
	for (u32 i = 0; i < layout.daas; ++i) {
		if (GlobalState::observeCancellation(ctx.cancelled)) return false;

		const auto [len, ztype] = decodeChunkEntry(data, daa, layout, i);
		if (!readChunk(ctx, len)) return false;
		if (!ctx.out_buf.prepare(daa.chunksize)) return false;

		const auto expected = expectedChunkSize(daa, tot, i == last_chunk);
		const auto outlen = decompressChunk(ctx, daa.chunksize, len, expected, ztype, layout.lzma_filter);
		if (!outlen || !writeValidatedChunk(ctx, *outlen, i == last_chunk, daa.chunksize,
			daa.isosize, tot)) return false;
	}

	return tot == daa.isosize;

}

/// Validate index extent before allocating storage and reading chunk metadata.
static bool extractDaaData(DaaContext& ctx, const daa_t& daa, VersionLayout& layout) {
	const auto end = ctx.fdi.tellg();
	const u64 indexBytes = layout.daa_dataz ? layout.daa_dataz : layout.daas_mem;
	if (!ctx.multi && (end == std::streampos(-1) ||
		static_cast<u64>(end) < static_cast<u64>(daa.size_offset) + indexBytes)) {
		return false;
	}
	DaaBuffer indexBuffer;
	if (!indexBuffer.prepare(layout.daas_mem)) return false;
	auto* daa_data = indexBuffer.data();

	if (!ctx.fdi.seekg(daa.size_offset)) return false;

	if (!readAndDecompressIndexTable(ctx, daa_data, layout)) return false;
	applyLameFilters(ctx, daa, daa_data, layout.daas_mem, layout.dolame);

	if (!ctx.fdi.seekg(daa.data_offset)) return false;

	// Cancellation returns false silently; indexBuffer releases the table
	// on every normal exit path.
	return processAllChunks(ctx, daa, daa_data, layout);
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
 *          observed, the function returns @c false through the output guard without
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
 *         detected while decoding.
 *
 * @note The output guard removes incomplete images on failure or cancellation.
 */
bool convertDaaToIso(const std::string &inputFile,
	const std::string &outputFile,
	std::atomic<std::size_t> *completedBytes, std::atomic<bool>* cancelled)
{

	if (GlobalState::observeCancellation(cancelled)) return false;

	DaaContext ctx;
	ctx.completedBytes = completedBytes;
	ctx.cancelled = cancelled;

	daa_codec::tinf_init(ctx.tinf);

	// Supply buffers before open so libstdc++ never needs a throwing filebuf allocation.
	constexpr auto size = DaaContext::streamSize;
	ctx.buffers.reset(new (std::nothrow) char[2 * size]);
	if (!ctx.buffers) return false;
	ctx.fdi.rdbuf()->pubsetbuf(ctx.buffers.get(), size);
	ctx.fdo.rdbuf()->pubsetbuf(ctx.buffers.get() + size, size);
	ctx.fdi.open(inputFile, std::ios::binary);
	if (!ctx.fdi) return false;

	ctx.fdo.open(outputFile, std::ios::binary | std::ios::trunc);
	if (!ctx.fdo) return false;

	ConversionOutputGuard guard(ctx.fdo, outputFile);
	daa_t daa;
	if (!ctx_read(ctx, &daa, sizeof(daa))) return false;
	swap_daa_if_be(&daa, std::endian::native == std::endian::big);

	if (!validateDaaHeader(daa, ctx)) return false;

	daa_codec::LzmaDec_Construct(&ctx.lzma);

	VersionLayout layout;
	if (!setupVersionData(ctx, daa, layout)) return false;

	if (!processPreDataRecords(ctx, daa)) return false;
	if (!setupMultiPartFiles(ctx, inputFile, daa)) return false;
	// setupMultiPartFiles leaves the stream at EOF. Only enforce the
	// physical extent for single-volume reads; split archives may span files.
	if (!extractDaaData(ctx, daa, layout)) return false;
	ctx.fdo.close();
	if (ctx.fdo.fail()) return false;
	guard.commit();
	return true;
}
