// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file checksum.cpp
 * @brief Readback telemetry, descriptor checksumming and regular-file CRC validation.
 */

module;
#include <tmmintrin.h>
#include <wmmintrin.h>

module isocmd.backend.write2usb.support.checksum;

import std;
import isocmd.backend.platform.posix;
import isocmd.backend.write2usb.state.task;
import isocmd.backend.write2usb.state.telemetry;

namespace usb_verify {
	/** @brief Detect whether the CPU supports hardware CRC-64 instructions. */
	bool checksumSupported() noexcept {
		return __builtin_cpu_supports("pclmul") && __builtin_cpu_supports("ssse3");
	}

	/**
	 * @brief Publish unavailable verification when required CPU instructions are missing.
	 * Returns false to skip verification without invalidating the completed write.
	 */
	bool checkVerificationSupport(ProgressInfo& row, bool supported) noexcept {
		if (row.verifyRequested && !supported) {
			row.verificationUnavailable.store(true);
			row.complete();
			return false;
		}
		return true;
	}

	namespace {
		inline constexpr std::uint64_t crcPolynomial = 0x42F0E1EBA9EA3693ULL;

		/** @brief x^exponent modulo the ECMA polynomial. */
		constexpr std::uint64_t crcXPow(unsigned exponent) noexcept {
			std::uint64_t v = 1;
			while (exponent--) {
				v = (v << 1) ^ ((v >> 63) ? crcPolynomial : 0);
			}
			return v;
		}

		/** @brief Low 64 bits of the polynomial quotient x^128 / P. */
		inline constexpr auto crcQuotient = [] {
			std::uint64_t remainder = crcPolynomial, quotient = 0;
			for (int i = 0; i < 64; ++i) {
				const auto bit = remainder >> 63;
				quotient = (quotient << 1) | bit;
				remainder = (remainder << 1) ^ (bit ? crcPolynomial : 0);
			}
			return quotient;
		}();

		/** @brief Reduce a 128-bit polynomial modulo the ECMA polynomial. */
		[[gnu::target("pclmul,ssse3")]]
		std::uint64_t crcReduce(__m128i sum) noexcept {
			const auto polynomial = _mm_set_epi64x(0, crcPolynomial);
			const auto reciprocal = _mm_set_epi64x(0, crcQuotient);
			// For sum = H*x^64 + L, the quotient is H XOR high(H*reciprocal).
			// Subtract its product with P (XOR in GF(2)) to obtain the remainder.
			const auto high = _mm_srli_si128(sum, 8);
			const auto quotient = _mm_xor_si128(high, _mm_srli_si128(
				_mm_clmulepi64_si128(high, reciprocal, 0), 8));
			return static_cast<std::uint64_t>(_mm_cvtsi128_si64(_mm_xor_si128(
				sum, _mm_clmulepi64_si128(quotient, polynomial, 0))));
		}

		/** @brief Load 16 bytes as a polynomial: first byte is the highest-degree coefficient. */
		[[gnu::target("pclmul,ssse3")]]
		__m128i crcLoad(const unsigned char* bytes) noexcept {
			const auto reverse = _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
			return _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes)), reverse);
		}

		/** @brief Multiply a 128-bit lane by x^k modulo P (keys = x^(k+64), x^k), unreduced. */
		[[gnu::target("pclmul,ssse3")]]
		__m128i crcShift(__m128i lane, __m128i keys) noexcept {
			return _mm_xor_si128(_mm_clmulepi64_si128(lane, keys, 0x11),
				_mm_clmulepi64_si128(lane, keys, 0x00));
		}

		/**
		 * @brief Fold complete 64-byte blocks with four independent 128-bit lanes.
		 * Each lane advances 64 bytes per block, so the carry-less multiplies of the
		 * four lanes overlap. The lanes are merged and reduced once at the end.
		 */
		[[gnu::target("pclmul,ssse3")]]
		std::uint64_t crcHardwareBlocks(std::uint64_t value, const unsigned char* bytes,
			std::size_t blocks) noexcept {
			auto l0 = _mm_xor_si128(crcLoad(bytes), _mm_set_epi64x(static_cast<long long>(value), 0));
			auto l1 = crcLoad(bytes + 16);
			auto l2 = crcLoad(bytes + 32);
			auto l3 = crcLoad(bytes + 48);
			bytes += 64;
			const auto fold = _mm_set_epi64x(static_cast<long long>(crcXPow(576)),
				static_cast<long long>(crcXPow(512)));
			while (--blocks) {
				l0 = _mm_xor_si128(crcShift(l0, fold), crcLoad(bytes));
				l1 = _mm_xor_si128(crcShift(l1, fold), crcLoad(bytes + 16));
				l2 = _mm_xor_si128(crcShift(l2, fold), crcLoad(bytes + 32));
				l3 = _mm_xor_si128(crcShift(l3, fold), crcLoad(bytes + 48));
				bytes += 64;
			}
			// CRC = sum(lane_i * x^(128*(3-i) + 64)) mod P: lane 3 sits 64 bits from the end.
			const auto k0 = _mm_set_epi64x(static_cast<long long>(crcXPow(512)), static_cast<long long>(crcXPow(448)));
			const auto k1 = _mm_set_epi64x(static_cast<long long>(crcXPow(384)), static_cast<long long>(crcXPow(320)));
			const auto k2 = _mm_set_epi64x(static_cast<long long>(crcXPow(256)), static_cast<long long>(crcXPow(192)));
			const auto k3 = _mm_set_epi64x(static_cast<long long>(crcXPow(128)), static_cast<long long>(crcXPow(64)));
			return crcReduce(_mm_xor_si128(_mm_xor_si128(crcShift(l0, k0), crcShift(l1, k1)),
				_mm_xor_si128(crcShift(l2, k2), crcShift(l3, k3))));
		}
	} // namespace

	/**
	 * @brief Incorporate the next data block into the running checksum.
	 */
	[[gnu::target("pclmul,ssse3")]]
	void Checksum64::update(const char* data, std::size_t size) noexcept {
		const auto* bytes = reinterpret_cast<const unsigned char*>(data);
		const auto blocks = size / 64;
		if (blocks) {
			value = crcHardwareBlocks(value, bytes, blocks);
			bytes += blocks * 64;
			size %= 64;
		}
		while (size >= 8) {
			std::uint64_t word;
			std::memcpy(&word, bytes, sizeof word);
			value = crcReduce(_mm_clmulepi64_si128(_mm_set_epi64x(0, value ^ __builtin_bswap64(word)),
				_mm_set_epi64x(0, crcXPow(64)), 0));
			bytes += 8;
			size -= 8;
		}
		// Multiply by x^(8*n) for the final partial word, without padding the CRC.
		if (size) {
			std::uint64_t word = 0;
			for (std::size_t i = 0; i < size; ++i) {
				word |= static_cast<std::uint64_t>(bytes[i]) << (56 - 8 * i);
			}
			value = crcReduce(_mm_clmulepi64_si128(_mm_set_epi64x(0, value ^ word),
				_mm_set_epi64x(0, std::uint64_t{1} << (8 * size)), 0));
		}
	}

	/**
	 * @brief Report whether the readback operation has observed cancellation.
	 */
	bool ReadbackProgress::cancelled() const noexcept {
		return observeUsbWriteCancellation(slot_.cancelToken, &slot_.cancelObserved);
	}

	/**
	 * @brief Switches the existing progress row to verification telemetry.
	 */
	ReadbackProgress::ReadbackProgress(ProgressInfo& slot, std::uint64_t total)
		: slot_(slot), total_(total),
		  estimator_(write_telemetry::Clock::now(), write_telemetry::windowsStallTimeoutSeconds) {
		slot_.progress.store(0);
		slot_.verificationSpeed.store(0);
		slot_.bytesVerified.store(0);
		slot_.readbackComplete.store(false);
		slot_.verifying.store(true);
	}

	/**
	 * @brief Updates cumulative readback bytes, percentage and sampled speed.
	 */
	void ReadbackProgress::record(std::size_t bytes) {
		done_ += bytes;
		slot_.bytesVerified.store(done_);
		if (done_ == total_) {
			slot_.readbackComplete.store(true);
		}
		if (total_) {
			slot_.progress.store(write_telemetry::transferPercent(done_, total_));
		}
		if (auto speed = estimator_.sample(done_, write_telemetry::Clock::now())) {
			slot_.verificationSpeed.store(*speed);
		}
	}

	/**
	 * @brief Publishes successful completion after caller-side checksum validation.
	 */
	bool ReadbackProgress::finish() {
		if (done_ != total_ || cancelled()) {
			return false;
		}
		slot_.progress.store(100);
		slot_.completed.store(true);
		return true;
	}

	/**
	 * @brief Computes a CRC over the requested descriptor range using repeated reads.
	 * Validates buffer and transfer alignment before reading. Checks cancellation
	 * between reads and retries interrupted system calls without double-counting bytes.
	 */
	bool readChecksum(int fd, std::uint64_t size, char* buffer, std::size_t bufferSize,
		std::size_t alignment, ReadbackProgress& progress, std::uint64_t& result) {
		if (!checksumSupported() || !buffer || !bufferSize || !alignment ||
			bufferSize % alignment || size % alignment ||
			reinterpret_cast<std::uintptr_t>(buffer) % alignment) {
			return false;
		}
		Checksum64 checksum;
		std::uint64_t done = 0;
		while (done < size) {
			if (progress.cancelled()) {
				return false;
			}
			const std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>(size - done, bufferSize));
			const posix::ssize_t n = posix::read(fd, buffer, count);
			if (n < 0 && posix::error() == posix::kEINTR) {
				continue;
			}
			if (n <= 0 || static_cast<std::size_t>(n) > count || static_cast<std::size_t>(n) % alignment) {
				return false;
			}
			checksum.update(buffer, static_cast<std::size_t>(n));
			done += static_cast<std::size_t>(n);
			progress.record(static_cast<std::size_t>(n));
		}
		result = checksum.value;
		return !progress.cancelled();
	}

	/**
	 * @brief Opens a target file without following a final-component symlink.
	 * Checks type and exact length before readback; a close failure also fails verification.
	 */
	bool verifyFile(const std::filesystem::path& path, std::uint64_t size, std::uint64_t expected,
		char* buffer, std::size_t bufferSize, ReadbackProgress& progress) {
		if (progress.cancelled()) {
			return false;
		}
		const int fd = posix::open(path.c_str(), posix::kO_RDONLY | posix::kO_CLOEXEC | posix::kO_NOFOLLOW | posix::kO_NONBLOCK);
		if (fd < 0) {
			return false;
		}
		posix::Stat st{};
		std::uint64_t actual = 0;
		bool ok = posix::fstat(fd, &st) == 0 && posix::isRegular(st.st_mode) && st.st_size >= 0 &&
			static_cast<std::uint64_t>(st.st_size) == size &&
			readChecksum(fd, size, buffer, bufferSize, 1, progress, actual) && actual == expected;
		if (posix::close(fd) != 0) {
			ok = false;
		}
		return ok;
	}
} // namespace usb_verify
