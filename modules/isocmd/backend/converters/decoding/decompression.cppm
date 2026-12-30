// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file decompression.cppm
 * @brief Shared DEFLATE, LZMA and x86 decoding routines for compressed images.
 */
// Modified for ISO Commander; modified version dated 2026-12-01.
// Shared dependency-free decompression, extracted from the DAA2ISO port.
// Original GPL-2.0-or-later notice retained for attribution.
// Embedded tinflate retains its Zlib license; LZMA and x86 BCJ retain their public-domain provenance.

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

/*
 * tinflate  -  tiny inflate
 *
 * Copyright (c) 2003 by Joergen Ibsen / Jibz
 * All Rights Reserved
 *
 * http://www.ibsensoftware.com/
 *
 * This software is provided 'as-is', without any express
 * or implied warranty.  In no event will the authors be
 * held liable for any damages arising from the use of
 * this software.
 *
 * Permission is granted to anyone to use this software
 * for any purpose, including commercial applications,
 * and to alter it and redistribute it freely, subject to
 * the following restrictions:
 *
 * 1. The origin of this software must not be
 *    misrepresented; you must not claim that you
 *    wrote the original software. If you use this
 *    software in a product, an acknowledgment in
 *    the product documentation would be appreciated
 *    but is not required.
 *
 * 2. Altered source versions must be plainly marked
 *    as such, and must not be misrepresented as
 *    being the original software.
 *
 * 3. This notice may not be removed or altered from
 *    any source distribution.
 */

export module isocmd.backend.converters.decoding.decompression;

import std;

export {
	namespace isocmd_decompression {
		inline constexpr unsigned LZMA_PROPS_SIZE = 5;
		inline constexpr int SZ_OK = 0;
		inline constexpr int TINF_OK = 0;

		/**
		 * @brief Retain caller-owned LZMA state between decoder calls.
		 * LZMA probability model adapted from Igor Pavlov's public-domain LZMA SDK.
		 */
		struct CLzmaDec {
			std::unique_ptr<std::uint16_t[]> probs;
			std::uint32_t numProbs;
			std::uint32_t dicSize;
			unsigned lc, lp, pb;
		};

		/** @brief Map Huffman code lengths and symbol positions to decoded values. */
		struct TINF_TREE {
			unsigned short table[16];
			unsigned short trans[288];
			static constexpr unsigned prefixBits = 9;
			unsigned width;
			std::uint16_t prefix[1u << prefixBits]; // symbol << 4 | code length, zero for fallback
		};

		/** @brief Store fixed DEFLATE trees and length and distance lookup tables. */
		struct TinfTables {
			TINF_TREE sltree, sdtree;
			std::uint8_t        length_bits[30];
			std::uint16_t       length_base[30];
			std::uint8_t        dist_bits[30];
			std::uint16_t       dist_base[30];
		};

		/**
		 * @brief Initialize the decoder storage before allocating its probability tables.
		 */
		void LzmaDec_Construct(CLzmaDec* p);

		/**
		 * @brief Parse the LZMA properties and prepare decoder storage.
		 */
		int LzmaDec_Allocate(CLzmaDec* p, const std::uint8_t* props, unsigned propsSize);

		/**
		 * @brief Reset adaptive probabilities before decoding an independent stream.
		 */
		void LzmaDec_Init(CLzmaDec* p);

		/**
		 * @brief Decode a bounded LZMA stream into the supplied output buffer.
		 */
		std::size_t lzma_decode_full(CLzmaDec* p, const std::uint8_t* in, std::size_t insz,
			std::uint8_t* out, std::size_t outsz);

		/**
		 * @brief Prepare the fixed Huffman tables and DEFLATE length and distance codes.
		 */
		void tinf_init(TinfTables& tt);

		/**
		 * @brief Inflate a raw DEFLATE stream and report the produced length.
		 */
		int tinf_uncompress(const TinfTables& tt, void* dest, std::size_t* destLen,
			const void* source, std::size_t sourceLen,
			const unsigned swapped_btype[3]);

		/**
		 * @brief Inflate the zlib payload and validate its framing and Adler-32 checksum.
		 */
		bool decodeZlib(std::span<const std::uint8_t> input, std::span<std::uint8_t> output);

		/**
		 * @brief Reverse the x86 branch conversion filter with zero initial offset and state.
		 */
		void decodeX86Bcj(std::span<std::uint8_t> data);
	} // namespace isocmd_decompression
}

namespace isocmd_decompression {
	using u8 = std::uint8_t;
	using u16 = std::uint16_t;
	using u32 = std::uint32_t;

	/**
	 * LZMA decoder (Igor Pavlov / 7-zip SDK, minimal subset)
	 * LZMA decoding logic from Igor Pavlov's public-domain LzmaDec.c
	 * (2008-11-06), distributed with DAA2ISO 0.1.7e.
	 * Adapted for one-shot compressed chunks: the caller's output buffer is the
	 * dictionary, and all mutable state remains local to each conversion.
	 */

	constexpr int SZ_ERROR_DATA = 1;

	using SRes = int;
	using CLzmaProb = std::uint16_t;
	namespace {
		constexpr unsigned kNumBitModelTotalBits = 11;
		constexpr unsigned kBitModelTotal = 1u << kNumBitModelTotalBits;
		constexpr unsigned kNumMoveBits = 5;
		constexpr unsigned kNumPosBitsMax = 4;
		constexpr unsigned kNumPosStatesMax = 1u << kNumPosBitsMax;
		constexpr unsigned kNumStates = 12;
		constexpr unsigned kNumLitStates = 7;
		constexpr unsigned kNumLenToPosStates = 4;
		constexpr unsigned kNumPosSlotBits = 6;
		constexpr unsigned kStartPosModelIndex = 4;
		constexpr unsigned kEndPosModelIndex = 14;
		constexpr unsigned kNumFullDistances = 1u << (kEndPosModelIndex >> 1);
		constexpr unsigned kNumAlignBits = 4;
		constexpr unsigned kMatchMinLen = 2;
		constexpr unsigned LenChoice = 0;
		constexpr unsigned LenChoice2 = LenChoice + 1;
		constexpr unsigned LenLow = LenChoice2 + 1;
		constexpr unsigned LenMid = LenLow + (kNumPosStatesMax << 3);
		constexpr unsigned LenHigh = LenMid + (kNumPosStatesMax << 3);
		constexpr unsigned kNumLenProbs = LenHigh + 256;

		/**
		 * Original SDK probability-model layout (no overlapping models).
		 */
		constexpr unsigned IsMatch = 0;
		constexpr unsigned IsRep = IsMatch + (kNumStates << kNumPosBitsMax);
		constexpr unsigned IsRepG0 = IsRep + kNumStates;
		constexpr unsigned IsRepG1 = IsRepG0 + kNumStates;
		constexpr unsigned IsRepG2 = IsRepG1 + kNumStates;
		constexpr unsigned IsRep0Long = IsRepG2 + kNumStates;
		constexpr unsigned PosSlot = IsRep0Long + (kNumStates << kNumPosBitsMax);
		constexpr unsigned SpecPos = PosSlot + (kNumLenToPosStates << kNumPosSlotBits);
		constexpr unsigned Align = SpecPos + kNumFullDistances - kEndPosModelIndex;
		constexpr unsigned LenCoder = Align + (1u << kNumAlignBits);
		constexpr unsigned RepLenCoder = LenCoder + kNumLenProbs;
		constexpr unsigned Literal = RepLenCoder + kNumLenProbs;
		constexpr unsigned LZMA_BASE_SIZE = 1846;
		constexpr unsigned LZMA_LIT_SIZE = 768;
		static_assert(Literal == LZMA_BASE_SIZE);

		/** @brief Signal that the LZMA decoder exhausted its input. */
		struct LzmaInputError {};
	} // namespace

	/**
	 * @brief Initialize the decoder storage before allocating its probability tables.
	 */
	void LzmaDec_Construct(CLzmaDec *p) {
		*p = {};
	}

	/**
	 * @brief Parse the LZMA properties and prepare decoder storage.
	 */
	SRes LzmaDec_Allocate(CLzmaDec *p, const u8 *props, unsigned propsSize) {
		if (propsSize < LZMA_PROPS_SIZE || props[0] >= 9 * 5 * 5) {
			return SZ_ERROR_DATA;
		}
		p->lc = props[0] % 9;
		p->lp = (props[0] / 9) % 5;
		p->pb = props[0] / 45;
		p->dicSize = static_cast<u32>(props[1]) | (static_cast<u32>(props[2]) << 8) |
			(static_cast<u32>(props[3]) << 16) | (static_cast<u32>(props[4]) << 24);
		if (p->dicSize < 4096) {
			p->dicSize = 4096;
		}

		const u32 num = LZMA_BASE_SIZE + (LZMA_LIT_SIZE << (p->lc + p->lp));
		if (p->probs && p->numProbs == num) {
			return SZ_OK;
		}
		p->probs = std::make_unique_for_overwrite<CLzmaProb[]>(num);
		p->numProbs = num;
		return SZ_OK;
	}

	/**
	 * @brief Reset adaptive probabilities before decoding an independent stream.
	 */
	void LzmaDec_Init(CLzmaDec *p) {
		std::fill_n(p->probs.get(), p->numProbs, static_cast<CLzmaProb>(kBitModelTotal >> 1));
	}

	/** @brief Keep the range and input cursor local to one independent chunk. */
	struct LzmaRange {
		const u8 *buf, *bufEnd;
		CLzmaProb *probs;
		unsigned lc, literalMask;
		u32 range, code;
	};

	/**
	 * @brief Refill the range decoder when its current interval becomes too small.
	 */
	static void lzma_normalize(LzmaRange *p) {
		if (p->range < (1u << 24)) [[unlikely]] {
			if (p->buf == p->bufEnd) [[unlikely]] {
				throw LzmaInputError{};
			}
			p->range <<= 8;
			p->code = (p->code << 8) | *p->buf++;
		}
	}

	/**
	 * @brief Decode one binary symbol and adapt its probability estimate.
	 */
	template <bool literal = false>
	[[gnu::always_inline]] static inline unsigned lzma_decode_bit(LzmaRange *p, CLzmaProb *prob) {
		lzma_normalize(p);
		const u32 ttt = *prob;
		const u32 bound = (p->range >> kNumBitModelTotalBits) * ttt;
		if constexpr (literal) {
			// Select the interval without branching on unpredictable literal bits.
			const u32 bit = p->code >= bound;
			const u32 mask = 0u - bit;
			p->code -= bound & mask;
			p->range = (bound & ~mask) | ((p->range - bound) & mask);
			// A signed right shift rounds down. Bias the decreasing case so
			// its delta is exactly -(ttt >> kNumMoveBits).
			constexpr u32 bias = (1u << kNumMoveBits) - 1;
			const int target = bias + ((kBitModelTotal - bias) & ~mask);
			const int delta = (target - static_cast<int>(ttt)) >> kNumMoveBits;
			*prob = static_cast<CLzmaProb>(static_cast<int>(ttt) + delta);
			return bit;
		}
		if (p->code < bound) {
			p->range = bound;
			*prob = static_cast<CLzmaProb>(ttt + ((kBitModelTotal - ttt) >> kNumMoveBits));
			return 0;
		}
		p->range -= bound;
		p->code -= bound;
		*prob = static_cast<CLzmaProb>(ttt - (ttt >> kNumMoveBits));
		return 1;
	}

	/**
	 * @brief Traverse an LZMA probability tree to recover a symbol.
	 */
	static unsigned lzma_tree_decode(LzmaRange *p, CLzmaProb *probs, unsigned bits) {
		unsigned symbol = 1;
		const unsigned limit = 1u << bits;
		for (unsigned i = 0; i < bits; ++i) {
			symbol = (symbol << 1) | lzma_decode_bit(p, probs + symbol);
		}
		return symbol - limit;
	}

	/**
	 * @brief Decode an LZMA match length for the current position state.
	 */
	[[gnu::always_inline]] static inline unsigned lzma_decode_len(LzmaRange *p, CLzmaProb *probs, unsigned posState) {
		if (lzma_decode_bit(p, probs + LenChoice) == 0) {
			return lzma_tree_decode(p, probs + LenLow + (posState << 3), 3);
		}
		if (lzma_decode_bit(p, probs + LenChoice2) == 0) {
			return 8 + lzma_tree_decode(p, probs + LenMid + (posState << 3), 3);
		}
		return 16 + lzma_tree_decode(p, probs + LenHigh, 8);
	}

	/**
	 * @brief Decode the low-order distance bits in reverse tree order.
	 */
	static u32 lzma_reverse_bits(LzmaRange *p, CLzmaProb *probs, unsigned bits) {
		u32 result = 0;
		unsigned symbol = 1;
		for (unsigned i = 0; i < bits; ++i) {
			const unsigned bit = lzma_decode_bit(p, probs + symbol);
			symbol = (symbol << 1) | bit;
			result |= static_cast<u32>(bit) << i;
		}
		return result;
	}

	/**
	 * @brief Reconstruct a back-reference distance from its slot and extra bits.
	 * Distances stay 32-bit as in the SDK; 0xffffffff is the end marker.
	 */
	static u32 lzma_decode_distance(LzmaRange *p, unsigned len) {
		const unsigned lenState = len < kNumLenToPosStates ? len : kNumLenToPosStates - 1;
		const unsigned posSlot = lzma_tree_decode(p, p->probs + PosSlot + (lenState << kNumPosSlotBits), 6);
		if (posSlot < kStartPosModelIndex) {
			return posSlot;
		}

		unsigned numDirectBits = (posSlot >> 1) - 1;
		u32 distance = 2 | (posSlot & 1);
		if (posSlot < kEndPosModelIndex) {
			distance <<= numDirectBits;
			return distance | lzma_reverse_bits(p, p->probs + SpecPos + distance - posSlot - 1, numDirectBits);
		}
		for (numDirectBits -= kNumAlignBits; numDirectBits != 0; --numDirectBits) {
			lzma_normalize(p);
			p->range >>= 1;
			distance <<= 1;
			if (p->code >= p->range) {
				p->code -= p->range;
				distance |= 1;
			}
		}
		return (distance << kNumAlignBits) | lzma_reverse_bits(p, p->probs + Align, kNumAlignBits);
	}

	/**
	 * @brief Decode a literal using the corresponding byte from a previous match.
	 */
	static unsigned lzma_matched_literal(LzmaRange *p, CLzmaProb *probs, unsigned matchByte) {
		unsigned symbol = 1, offs = 0x100;
		for (unsigned i = 0; i < 8; ++i) {
			matchByte <<= 1;
			const unsigned bit = matchByte & offs;
			const unsigned decoded = lzma_decode_bit<true>(p, probs + offs + bit + symbol);
			symbol = (symbol << 1) | decoded;
			offs &= decoded ? bit : ~bit;
		}
		return symbol;
	}

	/**
	 * @brief Decode a literal using the current LZMA context.
	 */
	[[gnu::always_inline]] static inline unsigned lzma_literal(LzmaRange *p, const u8 *out, std::size_t pos,
		unsigned state, u32 rep0) {
		CLzmaProb *probs = p->probs + Literal;
		if (pos != 0) {
			const unsigned prev = out[pos - 1];
			probs += LZMA_LIT_SIZE * (((pos & p->literalMask) << p->lc) +
			                         (prev >> (8 - p->lc)));
		}
		if (state < kNumLitStates) [[likely]] {
			unsigned symbol = 1;
			#pragma GCC unroll 8
			for (unsigned i = 0; i < 8; ++i) {
				symbol = (symbol << 1) | lzma_decode_bit<true>(p, probs + symbol);
			}
			return symbol - 256;
		}
		return lzma_matched_literal(p, probs, out[pos - rep0]);
	}

	/**
	 * @brief Select a repeated match distance and update the recent distance history.
	 */
	static void lzma_select_rep(LzmaRange *p, unsigned state, u32 (&reps)[4]) {
		u32 distance;
		if (lzma_decode_bit(p, p->probs + IsRepG1 + state) == 0) {
			distance = reps[1];
		} else {
			if (lzma_decode_bit(p, p->probs + IsRepG2 + state) == 0) {
				distance = reps[2];
			} else {
				distance = reps[3];
				reps[3] = reps[2];
			}
			reps[2] = reps[1];
		}
		reps[1] = reps[0];
		reps[0] = distance;
	}

	/** @brief Expand a validated match in non-overlapping spans, including self-references. */
	static void copyLzmaMatch(u8 *dest, u32 distance, unsigned length) {
		if (distance == 1) {
			std::fill_n(dest, length, dest[-1]);
			return;
		}
		const auto *source = dest - distance;
		// Each copy makes a longer prefix available for the next iteration.
		while (length > distance) {
			std::copy_n(source, distance, dest);
			dest += distance;
			length -= distance;
			distance *= 2;
		}
		std::copy_n(source, length, dest);
	}

	/**
	 * @brief Decode a bounded LZMA stream into the supplied output buffer.
	 * The decoder uses the original SDK's state transitions and a contiguous dictionary.
	 * Compressed chunks are independent streams, so streaming/refill state is unnecessary.
	 */
	std::size_t lzma_decode_full(CLzmaDec *decoder, const u8 *in, std::size_t insz,
		u8 *out, std::size_t outsz) {
		if (!decoder->probs || insz < 5 || in[0] != 0) {
			return 0;
		}
		LzmaRange local{in + 5, in + insz, decoder->probs.get(), decoder->lc,
			(1u << decoder->lp) - 1, 0xffffffffu, 0};
		auto *p = &local;
		const u32 posMask = (1u << decoder->pb) - 1;
		const u32 dictionary = decoder->dicSize;
		p->code = (static_cast<u32>(in[1]) << 24) | (static_cast<u32>(in[2]) << 16) |
			(static_cast<u32>(in[3]) << 8) | in[4];

		std::size_t pos = 0;
		unsigned state = 0;
		u32 reps[4] = {1, 1, 1, 1};
		try {
			for (;;) {
				// SDK FINISH_END also accepts a sized stream without an end marker.
				if (pos == outsz) {
					lzma_normalize(p);
					if (p->code == 0) {
						return pos;
					}
				}
				const unsigned posState = pos & posMask;
				const unsigned statePos = (state << kNumPosBitsMax) + posState;
				if (lzma_decode_bit(p, p->probs + IsMatch + statePos) == 0) {
					if (pos == outsz || (state >= kNumLitStates && reps[0] > pos)) {
						return 0;
					}
					out[pos] = static_cast<u8>(lzma_literal(p, out, pos, state, reps[0]));
					++pos;
					state = state < 4 ? 0 : (state < 10 ? state - 3 : state - 6);
					continue;
				}

				unsigned len;
				if (lzma_decode_bit(p, p->probs + IsRep + state) == 0) {
					len = lzma_decode_len(p, p->probs + LenCoder, posState);
					const u32 distance = lzma_decode_distance(p, len);
					if (distance == 0xffffffffu) {
						lzma_normalize(p);
						return p->code == 0 ? pos : 0;
					}
					if (distance >= pos || distance >= dictionary) {
						return 0;
					}
					reps[3] = reps[2]; reps[2] = reps[1]; reps[1] = reps[0];
					reps[0] = distance + 1;
					state = state < kNumLitStates ? 7 : 10;
				} else {
					if (pos == 0 || pos == outsz) {
						return 0;
					}
					if (lzma_decode_bit(p, p->probs + IsRepG0 + state) == 0) {
						if (lzma_decode_bit(p, p->probs + IsRep0Long + statePos) == 0) {
							if (reps[0] > pos || reps[0] > dictionary) {
								return 0;
							}
							out[pos] = out[pos - reps[0]];
							++pos;
							state = state < kNumLitStates ? 9 : 11;
							continue;
						}
					} else {
						lzma_select_rep(p, state, reps);
					}
					len = lzma_decode_len(p, p->probs + RepLenCoder, posState);
					state = state < kNumLitStates ? 8 : 11;
				}

				len += kMatchMinLen;
				if (reps[0] > pos || reps[0] > dictionary || len > outsz - pos) {
					return 0;
				}
				copyLzmaMatch(out + pos, reps[0], len);
				pos += len;
			}
		} catch (const LzmaInputError &) {
			return 0;
		}
	}

	/**
	 * tinflate – Luigi Auriemma's modified tiny inflate (btype table swapped)
	 * Original tinflate by Joergen Ibsen; altered by Luigi Auriemma and ISO Commander.
	 * NOTE: All previously static/global tinflate state is now per-instance,
	 * owned by the caller, and passed explicitly to every function.
	 */

	constexpr int TINF_DATA_ERROR = -3;
	/** @brief Track the compressed bit stream and output bounds for one DEFLATE operation. */
	struct TINF_DATA {
		const u8      *source;
		unsigned int   tag;
		unsigned int   bitcount;
		bool           inputExhausted;
		u8            *dest;
		std::size_t        *destLen;
		std::size_t         sourceLen;
		std::size_t         sourceSize;
		std::size_t         destSize;
		TINF_TREE      ltree;
		TINF_TREE      dtree;
	};

	static const u8 clcidx[] = {
		16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
	};

	/**
	 * @brief Populate extra-bit counts and base values for DEFLATE codes.
	 */
	static void tinf_build_bits_base(u8 *bits, u16 *base, int delta, int first) {
		int i, sum;
		for (i = 0; i < delta; ++i) {
			bits[i] = 0;
		}
		for (i = 0; i < 30 - delta; ++i) {
			bits[i+delta] = i/delta;
		}
		for (sum = first, i = 0; i < 30; ++i) { base[i] = sum; sum += 1 << bits[i]; }
	}

	/** @brief Replicate short canonical codes across all unused high bits of an LSB-first prefix. */
	static void tinf_build_prefix(TINF_TREE &tree) {
		constexpr unsigned width = TINF_TREE::prefixBits;
		static constexpr auto reversed = [] {
			std::array<unsigned short, 1u << width> result{};
			for (unsigned i = 1; i < result.size(); ++i) {
				result[i] = (result[i >> 1] >> 1) | ((i & 1) << (width - 1));
			}
			return result;
		}();
		// Small distance and code-length alphabets rarely need all nine bits.
		tree.width = 15;
		while (tree.width > 1 && !tree.table[tree.width]) {
			--tree.width;
		}
		tree.width = std::min(tree.width, width);
		std::fill_n(tree.prefix, 1u << tree.width, 0);
		unsigned code = 0, index = 0;
		for (unsigned len = 1; len <= tree.width; ++len) {
			code <<= 1;
			for (unsigned n = 0; n < tree.table[len]; ++n) {
				const auto entry = (tree.trans[index++] << 4) | len;
				const unsigned start = reversed[code++] >> (width - len);
				for (unsigned i = start; i < (1u << tree.width); i += 1u << len) {
					tree.prefix[i] = static_cast<u16>(entry);
				}
			}
		}
	}

	/**
	 * @brief Construct the fixed literal and distance Huffman tables.
	 */
	static void tinf_build_fixed_trees(TINF_TREE *lt, TINF_TREE *dt) {
		int i;
		std::fill_n(lt->table, 16, 0);
		std::fill_n(dt->table, 16, 0);
		lt->table[7] = 24; lt->table[8] = 152; lt->table[9] = 112;
		for (i = 0; i < 24; ++i) {
			lt->trans[i]           = 256+i;
		}
		for (i = 0; i < 144; ++i) {
			lt->trans[24+i]         = i;
		}
		for (i = 0; i < 8; ++i) {
			lt->trans[24+144+i]     = 280+i;
		}
		for (i = 0; i < 112; ++i) {
			lt->trans[24+144+8+i]   = 144+i;
		}
		dt->table[5] = 32;
		for (i = 0; i < 32; ++i) {
			dt->trans[i] = i;
		}
		tinf_build_prefix(*lt);
		tinf_build_prefix(*dt);
	}

	/**
	 * @brief Build a canonical Huffman decoding table from code lengths.
	 */
	static bool tinf_build_tree(TINF_TREE *t, const u8 *lengths, unsigned num) {
		unsigned short offs[16];
		unsigned i, sum;
		for (i = 0; i < 16; ++i) {
			t->table[i] = 0;
		}
		for (i = 0; i < num; ++i) {
			t->table[lengths[i]]++;
		}
		t->table[0] = 0;
		// Reject oversubscribed Huffman trees; incomplete trees are allowed.
		int remaining = 1;
		for (i = 1; i < 16; ++i) {
			remaining = 2 * remaining - t->table[i];
			if (remaining < 0) {
				return false;
			}
		}
		for (sum = 0, i = 0; i < 16; ++i) { offs[i] = sum; sum += t->table[i]; }
		for (i = 0; i < num; ++i) {
			if (lengths[i]) {
				t->trans[offs[lengths[i]]++] = i;
			}
		}
		tinf_build_prefix(*t);
		return true;
	}

	/**
	 * @brief Prepare the fixed Huffman tables and DEFLATE length and distance codes.
	 */
	void tinf_init(TinfTables &tt) {
		tinf_build_fixed_trees(&tt.sltree, &tt.sdtree);
		tinf_build_bits_base(tt.length_bits, tt.length_base, 4, 3);
		tinf_build_bits_base(tt.dist_bits,   tt.dist_base,   2, 1);
		tt.length_bits[28] = 0; tt.length_base[28] = 258;
	}

	/** @brief Buffer whole bytes without requiring padding after the compressed stream. */
	static void tinf_refill(TINF_DATA *d, unsigned needed) {
		while (d->bitcount < needed && d->sourceLen < d->sourceSize) {
			d->tag |= static_cast<unsigned>(*d->source++) << d->bitcount;
			++d->sourceLen;
			d->bitcount += 8;
		}
	}

	/** @brief Read a bit field and apply the specified base value. */
	static unsigned tinf_read_bits(TINF_DATA *d, unsigned num, unsigned base) {
		tinf_refill(d, num);
		if (d->bitcount < num) {
			d->inputExhausted = true;
			return base;
		}
		const auto value = d->tag & ((1u << num) - 1);
		d->tag >>= num;
		d->bitcount -= num;
		return value + base;
	}

	/** @brief Decode short codes directly and walk the canonical tree for longer codes. */
	static int tinf_decode_symbol(TINF_DATA *d, const TINF_TREE *t) {
		const unsigned width = t->width;
		tinf_refill(d, width);
		const unsigned entry = t->prefix[d->tag & ((1u << width) - 1)];
		const unsigned bits = entry & 15;
		if (bits != 0 && bits <= d->bitcount && !d->inputExhausted) {
			d->tag >>= bits;
			d->bitcount -= bits;
			return entry >> 4;
		}
		int sum = 0, cur = 0;
		// DEFLATE codes are at most 15 bits long. An incomplete or invalid
		// tree must not let the lookup run past the code-length table.
		for (int len = 1; len < 16; ++len) {
			cur = 2 * cur + tinf_read_bits(d, 1, 0);
			if (d->inputExhausted) {
				return TINF_DATA_ERROR;
			}
			sum += t->table[len]; cur -= t->table[len];
			if (cur < 0) {
				return t->trans[sum + cur];
			}
		}
		return TINF_DATA_ERROR;
	}

	/**
	 * @brief Read the dynamic literal and distance tables for a DEFLATE block.
	 */
	static int tinf_decode_trees(TINF_DATA *d, TINF_TREE *lt, TINF_TREE *dt) {
		TINF_TREE code_tree;
		u8 lengths[288+32];
		unsigned hlit = tinf_read_bits(d,5,257);
		unsigned hdist= tinf_read_bits(d,5,1);
		unsigned hclen= tinf_read_bits(d,4,4);
		unsigned i, num, length;
		for (i = 0; i < 19; ++i) {
			lengths[i] = 0;
		}
		for (i = 0; i < hclen; ++i) { unsigned clen = tinf_read_bits(d,3,0); lengths[clcidx[i]] = clen; }
		if (d->inputExhausted || !tinf_build_tree(&code_tree, lengths, 19)) {
			return TINF_DATA_ERROR;
		}
		for (num = 0; num < hlit+hdist; ) {
			int sym = tinf_decode_symbol(d, &code_tree);
			if (sym < 0) {
				return TINF_DATA_ERROR;
			}
			switch (sym) {
				case 16: {
					if (num == 0) {
						return TINF_DATA_ERROR;
					}
					u8 prev = lengths[num-1];
					length = tinf_read_bits(d,2,3);
					if (d->inputExhausted || length > hlit + hdist - num) {
						return TINF_DATA_ERROR;
					}
					for (; length; --length) {
						lengths[num++] = prev;
					}
					break;
				}
				case 17: {
					length = tinf_read_bits(d,3,3);
					if (d->inputExhausted || length > hlit + hdist - num) {
						return TINF_DATA_ERROR;
					}
					for (; length; --length) {
						lengths[num++] = 0;
					}
					break;
				}
				case 18: {
					length = tinf_read_bits(d,7,11);
					if (d->inputExhausted || length > hlit + hdist - num) {
						return TINF_DATA_ERROR;
					}
					for (; length; --length) {
						lengths[num++] = 0;
					}
					break;
				}
				default: lengths[num++] = sym; break;
			}
		}
		if (!lengths[256] || !tinf_build_tree(lt, lengths, hlit) ||
			!tinf_build_tree(dt, lengths+hlit, hdist)) {
			return TINF_DATA_ERROR;
		}
		return TINF_OK;
	}

	/** @brief Expand a validated match without changing overlapping-copy semantics. */
	static void tinf_copy_match(std::uint8_t* dest, int length, int offs) {
		// Avoid explicit memcpy and memset calls here: static musl LTO builds
		// failed decoder tests with either call. Alpine GCC 15.2 static LTO
		// builds were previously observed to eliminate memcpy in the MDF
		// converter, leaving the output buffer zeroed. Standard algorithms
		// passed the static converter tests for this decoder.
		if (offs == 1) {
			const auto value = dest[-1];
			std::fill_n(dest, length, value);
		} else if (offs >= length) {
			std::copy_n(dest - offs, length, dest);
		} else {
			// Overlapping matches must consume newly produced bytes.
			for (int i = 0; i < length; ++i) {
				dest[i] = dest[i-offs];
			}
		}
	}

	/**
	 * @brief Expand literals and length-distance pairs until the end of the block.
	 */
	static int tinf_inflate_block_data(TINF_DATA *d, const TINF_TREE *lt, const TINF_TREE *dt,
		const TinfTables &tt) {
		while (1) {
			int sym = tinf_decode_symbol(d, lt);
			if (sym < 0) {
				return TINF_DATA_ERROR;
			}
			if (sym == 256) {
				break;
			}
			if (sym < 256) {
				if ((*d->destLen+1) > d->destSize) {
					return TINF_DATA_ERROR;
				}
				*d->dest++ = sym; *d->destLen += 1;
			} else {
				sym -= 257;
				if (sym < 0 || sym > 28) {
					return TINF_DATA_ERROR;
				}
				int length = tinf_read_bits(d, tt.length_bits[sym], tt.length_base[sym]);
				int dist   = tinf_decode_symbol(d, dt);
				if (dist < 0 || dist > 29) {
					return TINF_DATA_ERROR;
				}
				int offs   = tinf_read_bits(d, tt.dist_bits[dist], tt.dist_base[dist]);
				if (d->inputExhausted || offs <= 0 || static_cast<std::size_t>(offs) > *d->destLen ||
					(*d->destLen+length) > d->destSize) {
					return TINF_DATA_ERROR;
				}
				tinf_copy_match(d->dest, length, offs);
				d->dest += length; *d->destLen += length;
			}
		}
		return TINF_OK;
	}

	/**
	 * @brief Validate the stored block length and copy its uncompressed bytes.
	 */
	static int tinf_inflate_uncompressed_block(TINF_DATA *d) {
		// Discard alignment bits and return any prefetched whole bytes to the stream.
		d->source -= d->bitcount / 8;
		d->sourceLen -= d->bitcount / 8;
		d->tag = 0;
		if ((d->sourceLen+4) > d->sourceSize) {
			return TINF_DATA_ERROR;
		}
		unsigned length    = (unsigned)d->source[1]<<8 | d->source[0];
		unsigned invlength = (unsigned)d->source[3]<<8 | d->source[2];
		if (length != (~invlength & 0xffff)) {
			return TINF_DATA_ERROR;
		}
		d->source += 4; d->sourceLen += 4;
		if ((d->sourceLen+length) > d->sourceSize) {
			return TINF_DATA_ERROR;
		}
		if ((*d->destLen+length) > d->destSize) {
			return TINF_DATA_ERROR;
		}
		for (unsigned i = length; i; --i) {
			*d->dest++ = *d->source++;
		}
		d->bitcount = 0; d->sourceLen += length; *d->destLen += length;
		return TINF_OK;
	}

	/**
	 * @brief Inflate a raw DEFLATE stream and report the produced length.
	 */
	int tinf_uncompress(const TinfTables &tt,
		void *dest, std::size_t *destLen,
		const void *source, std::size_t sourceLen,
		const unsigned swapped_btype[3]) {
		TINF_DATA d;
		d.source     = (const u8 *)source;
		d.tag        = 0;
		d.bitcount   = 0;
		d.inputExhausted = false;
		d.dest       = (u8 *)dest;
		d.destLen    = destLen;
		d.sourceLen  = 0;
		d.sourceSize = sourceLen;
		d.destSize   = *destLen;
		*destLen = 0;
		int bfinal;
		do {
			bfinal = tinf_read_bits(&d, 1, 0);
			unsigned btype = tinf_read_bits(&d, 2, 0);
			if (d.inputExhausted) {
				return TINF_DATA_ERROR;
			}
			int res;
			if      (btype == swapped_btype[0]) {
				res = tinf_inflate_uncompressed_block(&d);
			} else if (btype == swapped_btype[1]) {
				res = tinf_inflate_block_data(&d, &tt.sltree, &tt.sdtree, tt);
			} else if (btype == swapped_btype[2]) {
				if (tinf_decode_trees(&d, &d.ltree, &d.dtree) != TINF_OK) {
					return TINF_DATA_ERROR;
				}
				res = tinf_inflate_block_data(&d, &d.ltree, &d.dtree, tt);
			} else {
				return TINF_DATA_ERROR;
			}
			if (res != TINF_OK) {
				return TINF_DATA_ERROR;
			}
		} while (!bfinal);
		return TINF_OK;
	}

	/**
	 * @brief Inflate the zlib payload and validate its framing and Adler-32 checksum.
	 */
	bool decodeZlib(std::span<const std::uint8_t> input, std::span<std::uint8_t> output) {
		if (input.size() < 6 || (input[0] & 15) != 8 || (input[0] >> 4) > 7 ||
			((unsigned(input[0]) << 8) | input[1]) % 31 != 0 || (input[1] & 32)) {
			return false;
		}
		static const auto tables = [] {
			TinfTables fixed{};
			tinf_init(fixed);
			return fixed;
		}();
		constexpr unsigned types[] = {0, 1, 2};
		auto size = output.size();
		if (tinf_uncompress(tables, output.data(), &size, input.data() + 2,
				input.size() - 6, types) != TINF_OK || size != output.size()) {
			return false;
		}
		std::uint32_t a = 1, b = 0;
		// 5552 bytes keep both sums within 32 bits even for all-0xff input.
		constexpr std::size_t maxBatch = 5552;
		while (!output.empty()) {
			const auto count = std::min(maxBatch, output.size());
			for (const auto byte : output.first(count)) {
				a += byte;
				b += a;
			}
			a %= 65521;
			b %= 65521;
			output = output.subspan(count);
		}
		std::uint32_t expected = 0;
		for (std::size_t i = input.size() - 4; i < input.size(); ++i) {
			expected = (expected << 8) | input[i];
		}
		return expected == ((b << 16) | a);
	}

	/**
	 * @brief Reverse the x86 branch conversion filter with zero initial offset and state.
	 * x86 BCJ decoder adapted from Igor Pavlov's public-domain LZMA SDK
	 * Bra86.c (2008-10-04). Each stream starts with IP/state zero.
	 */
	void decodeX86Bcj(std::span<std::uint8_t> data) {
		if (data.size() < 5) {
			return;
		}
		constexpr unsigned allowed[] = {1, 1, 1, 0, 1, 0, 0, 0};
		constexpr unsigned bits[] = {0, 1, 2, 2, 3, 3, 3, 3};
		const auto msByte = [](std::uint8_t b) { return b == 0 || b == 0xff; };
		std::size_t previous = std::numeric_limits<std::size_t>::max();
		unsigned mask = 0;
		for (std::size_t pos = 0; pos <= data.size() - 5;) {
			if ((data[pos] & 0xfe) != 0xe8) { ++pos; continue; }
			const auto distance = pos - previous;
			mask = distance > 3 ? 0 : (mask << (distance - 1)) & 7;
			previous = pos;
			if ((mask && (!allowed[mask] || msByte(data[pos + 4 - bits[mask]]))) || !msByte(data[pos + 4])) {
				mask = ((mask << 1) & 7) | 1;
				++pos;
				continue;
			}
			std::uint32_t source = 0;
			for (unsigned j = 0; j < 4; ++j) {
				source |= std::uint32_t(data[pos + 1 + j]) << (8 * j);
			}
			std::uint32_t dest;
			for (;;) {
				dest = source - (static_cast<std::uint32_t>(pos) + 5);
				if (!mask) {
					break;
				}
				const auto shift = bits[mask] * 8;
				if (!msByte(static_cast<std::uint8_t>(dest >> (24 - shift)))) {
					break;
				}
				source = dest ^ ((std::uint32_t{1} << (32 - shift)) - 1);
			}
			for (unsigned j = 0; j < 3; ++j) {
				data[pos + 1 + j] = static_cast<std::uint8_t>(dest >> (8 * j));
			}
			data[pos + 4] = (dest & 0x01000000u) ? 0xff : 0;
			pos += 5;
		}
	}
} // namespace isocmd_decompression
