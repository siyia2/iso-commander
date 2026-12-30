// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file telemetry.cppm
 * @brief Shared USB transfer timing, speed estimation and percentage calculation.
 */

export module isocmd.backend.write2usb.state.telemetry;

import std;
import isocmd.backend.write2usb.state.task;

export namespace write_telemetry {
	/**
	 * @brief Monotonic clock used for transfer timing and speed sampling.
	 */
	using Clock = std::chrono::steady_clock;

	/**
	 * @brief Stall display timeout for raw-image writes, in seconds.
	 */
	inline constexpr int rawStallTimeoutSeconds = 60;

	/**
	 * @brief Stall display timeout for Windows writes and readback verification, in seconds.
	 */
	inline constexpr int windowsStallTimeoutSeconds = 300;

	/**
	 * @brief Smooths transfer-speed readings so bursty USB I/O does not make the display flicker.
	 *
	 * Samples less than one second after the last progress baseline are ignored.
	 * New measurements are blended with earlier ones, with stronger smoothing
	 * below 10 MiB/s. During a pause, the caller retains the last displayed speed
	 * until the stall timeout, measured from the first eligible no-progress sample.
	 * The estimator is intended for use by a single sampling thread.
	 */
	class SpeedEstimator {
	public:
		/**
		 * @brief Initializes the estimator with a zero-byte baseline.
		 *
		 * @param start Transfer start timestamp.
		 * @param stallTimeoutSeconds Seconds of observed inactivity before reporting zero.
		 */
		explicit SpeedEstimator(Clock::time_point start, int stallTimeoutSeconds)
			: stallTimeoutSeconds_(stallTimeoutSeconds), lastUpdate_(start), stallStart_(start) {}

		/**
		 * @brief Updates the speed estimate from a cumulative byte count and timestamp.
		 *
		 * @param currentWritten Cumulative transferred bytes, normally nondecreasing.
		 * @param now Current sample timestamp from the same clock.
		 * @return Speed in MiB/s, or std::nullopt to retain the previous display.
		 * @note A decreasing byte count is treated as no progress.
		 */
		std::optional<double> sample(std::uint64_t currentWritten, Clock::time_point now) {
			const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				now - lastUpdate_).count();
			if (elapsedMs < kMinUpdateIntervalMs) {
				return std::nullopt;
			}

			const std::uint64_t delta = (currentWritten >= lastWritten_) ? (currentWritten - lastWritten_) : 0;
			return delta > 0 ? onProgress(currentWritten, delta, elapsedMs, now)
			                 : onNoProgress(now);
		}

	private:
		/**
		 * @brief Smoothing factor for normal speeds (0.2 is used below 10 MiB/s).
		 */
		static constexpr double kAlpha = 0.3;

		/**
		 * @brief Minimum elapsed time from the last progress baseline, in milliseconds.
		 */
		static constexpr int kMinUpdateIntervalMs = 1000;

		/**
		 * @brief Time without progress after which the speed is reported as 0.
		 */
		const int stallTimeoutSeconds_;

		/**
		 * @brief Blends the measured speed with the previous estimate and resets the baseline.
		 *
		 * @param currentWritten Current cumulative transferred bytes.
		 * @param delta Bytes transferred since the previous baseline (> 0).
		 * @param elapsedMs Milliseconds since that baseline.
		 * @param now Current timestamp, which becomes the new baseline.
		 * @return Smoothed transfer speed in MiB/s.
		 */
		double onProgress(std::uint64_t currentWritten, std::uint64_t delta, long long elapsedMs,
			Clock::time_point now) {
			stalled_ = false;

			const double instant = (static_cast<double>(delta) / (1024.0 * 1024.0)) / (elapsedMs / 1000.0);
			// Heavier smoothing for slow drives (< 10 MiB/s) to reduce display
			// jitter from bursty O_DIRECT writes at low throughput.
			const double factor = (instant < 10.0) ? 0.2 : kAlpha;

			smoothed_ = haveEstimate_ ? (factor * instant + (1.0 - factor) * smoothed_) : instant;
			haveEstimate_ = true;

			// Only reset the baseline when bytes actually arrived — this keeps
			// `elapsed` spanning back to the last real data point instead of an
			// arbitrary polling tick, which would truncate the window to ~1s and
			// produce a spurious floor (one write chunk per interval) on
			// slow/bursty O_DIRECT writers.
			lastWritten_ = currentWritten;
			lastUpdate_  = now;
			return smoothed_;
		}

		/**
		 * @brief Tracks stalls without resetting the measurement baseline.
		 *
		 * @param now Current timestamp, also the stall start on the first no-progress sample.
		 * @return Zero after the configured timeout; otherwise std::nullopt.
		 * @note Reporting zero does not reset the internal smoothed estimate.
		 */
		std::optional<double> onNoProgress(Clock::time_point now) {
			if (!stalled_) {
				stalled_    = true;
				stallStart_ = now;
			}
			const auto stallSeconds = std::chrono::duration_cast<std::chrono::seconds>(
				now - stallStart_).count();
			// Deliberately do NOT touch lastWritten_/lastUpdate_ here — let the
			// elapsed window keep growing while a slow write is still in flight,
			// so the eventual speed sample reflects the true transfer duration.
			if (stallSeconds >= stallTimeoutSeconds_) {
				return 0.0;
			}
			return std::nullopt;
		}

		/**
		 * @brief Last progress baseline timestamp.
		 */
		Clock::time_point lastUpdate_;

		/**
		 * @brief First eligible no-progress timestamp.
		 */
		Clock::time_point stallStart_;

		/**
		 * @brief Cumulative bytes at the baseline.
		 */
		std::uint64_t     lastWritten_  = 0;

		/**
		 * @brief Last internal speed estimate in MiB/s.
		 */
		double            smoothed_     = 0.0;

		/**
		 * @brief Whether a speed estimate exists.
		 */
		bool              haveEstimate_ = false;

		/**
		 * @brief Whether a stall is being tracked.
		 */
		bool              stalled_      = false;
	};

	/**
	 * @brief Calculates the integer transfer percentage, capped at 99.
	 *
	 * @param written Bytes transferred in the current phase.
	 * @param total Expected bytes in the current phase.
	 * @pre total > 0.
	 * @return Truncated percentage in the range 0–99.
	 * @note The writer or verifier publishes 100 only after successful completion.
	 */
	inline int transferPercent(std::uint64_t written, std::uint64_t total) {
		return static_cast<int>(std::min(99.0, (static_cast<double>(written) / total) * 100.0));
	}

	/** @brief Publish logical bytes, percent and the sampled transfer rate together. */
	inline void update(ProgressInfo& row, SpeedEstimator& estimator,
		const std::atomic<std::uint64_t>& written, std::uint64_t total) {
		const auto now = Clock::now();
		const auto bytes = written.load();
		row.bytesWritten.store(bytes);
		row.progress.store(transferPercent(bytes, total));
		if (auto speed = estimator.sample(bytes, now)) {
			row.speed.store(*speed);
		}
	}

	/** @brief Calculate average MiB/s at the original millisecond resolution. */
	inline double averageSpeed(std::uint64_t bytes, Clock::time_point start) {
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
		return ms.count() > 0 ? (bytes / (1024.0 * 1024.0)) / (ms.count() / 1000.0) : 0.0;
	}
} // namespace write_telemetry
