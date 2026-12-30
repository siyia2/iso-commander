// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file task.cppm
 * @brief USB task identity, settings, cancellation and progress synchronization types.
 */

export module isocmd.backend.write2usb.state.task;

import std;

export {
	/**
	 * @brief Remove ASCII whitespace from an ISO index or device path.
	 */
	inline std::string_view trimMappingPart(std::string_view part) {
		constexpr std::string_view whitespace = " \t\n\r\f\v";
		const auto first = part.find_first_not_of(whitespace);
		if (first == std::string_view::npos) {
			return {};
		}
		return part.substr(first, part.find_last_not_of(whitespace) - first + 1);
	}


	/**
	 * @brief Checks immediate or latched cancellation of a USB write.
	 *
	 * @param token Batch stop token; an empty token checks only the global flag.
	 * @return true if the global cancellation flag or the token requests a stop.
	 * @note The UI latches cancellation in the batch stop state before resetting the
	 *       global flag, so outstanding workers remain cancelled after UI recovery.
	 */
	bool isUsbWriteCancelled(const std::stop_token& token = {}) noexcept;

	/**
	 * @brief Record a stop actually observed by this worker, rather than a later request.
	 */
	bool observeUsbWriteCancellation(const std::stop_token& token, std::atomic<bool>* observed) noexcept;

	/** @brief Validated target metadata carried from selection to the open device. */
	struct TargetSnapshot {
		std::optional<std::uint64_t> sequence{};
		std::uint64_t capacity = 0;

		/**
		 * @brief Security: 10 — Validate the opened target before a destructive operation.
		 *
		 * @param fd Open descriptor for the whole target device.
		 * @param minimum Required bytes including any raw sector padding.
		 * @return False for a non-block device, failed required query, changed
		 * generation or capacity, or insufficient space.
		 * @note Zero capacity means no size snapshot. A nonzero minimum still
		 * requires a capacity query. A missing sequence disables generation matching.
		 */
		bool matches(int fd, std::uint64_t minimum = 0) const;
	};

	/**
	 * @brief Information about an ISO image file.
	 */
	struct IsoInfo {
		/**
		 * @brief Full filesystem path to the ISO file.
		 */
		std::string path;

		/**
		 * @brief Filename without the directory path.
		 */
		std::string filename;

		/**
		 * @brief ISO size in bytes.
		 */
		std::uint64_t size;

		/**
		 * @brief Human-readable size (e.g., "4.20 GiB").
		 */
		std::string sizeStr;

		TargetSnapshot target{};
	};

	/** @brief Build display metadata for an already sized ISO path. */
	IsoInfo makeIsoInfo(const std::string& path, const std::filesystem::path& fsPath, std::uint64_t size);

	/**
	 * @brief Holds one USB task's identity, settings and live progress telemetry.
	 *
	 * Identity and settings are initialized before dispatch; only atomic fields
	 * are updated while workers and the UI share a row. Moving a row transfers
	 * metadata and loads the atomic values individually, not as a coherent snapshot.
	 * Rows must remain at stable addresses while workers use them.
	 */
	struct ProgressInfo final {
		/**
		 * @brief Display filename of the source image.
		 */
		std::string filename;

		/**
		 * @brief Target device path.
		 */
		std::string device;

		/**
		 * @brief Formatted source image size.
		 */
		std::string totalSize;

		/**
		 * @brief Full source image path.
		 */
		std::string sourcePath;

		/**
		 * @brief Shared batch token; not reset after dispatch.
		 */
		std::stop_token cancelToken;

		/**
		 * @brief Settings snapshot; unset for standalone callers.
		 */
		std::optional<bool> bufferedWrites;

		TargetSnapshot target{};

		/**
		 * @brief Readback requested; immutable during execution.
		 */
		bool verifyRequested = false;

		/** @brief Requested verification is unavailable on this CPU. */
		std::atomic<bool> verificationUnavailable{false};

		/**
		 * @brief Readback started; retained in terminal states.
		 */
		std::atomic<bool> verifying{false};

		/**
		 * @brief Bytes read back, not necessarily CRC-matched.
		 */
		std::atomic<std::uint64_t> bytesVerified{0};

		/**
		 * @brief All expected bytes were read, regardless of the checksum result.
		 */
		std::atomic<bool> readbackComplete{false};

		/**
		 * @brief Write and final flush succeeded.
		 */
		std::atomic<bool> writeCompleted{false};

		/**
		 * @brief Write succeeded and any available requested verification succeeded.
		 */
		std::atomic<bool> completed{false};

		/**
		 * @brief Worker observed a stop request.
		 */
		std::atomic<bool> cancelObserved{false};

		/**
		 * @brief A task failure was reported.
		 */
		std::atomic<bool> failed{false};

		/**
		 * @brief Writer-reported cumulative bytes.
		 */
		std::atomic<std::uint64_t> bytesWritten{0};

		/**
		 * @brief Current write or readback percentage.
		 */
		std::atomic<int> progress{0};

		/**
		 * @brief Live write speed, then write-only average (MiB/s).
		 */
		std::atomic<double> speed{0.0};

		/**
		 * @brief Live readback speed in MiB/s.
		 */
		std::atomic<double> verificationSpeed{0.0};

		/** @brief Report a failed task, returning the corresponding operation result. */
		bool fail() noexcept {
			failed.store(true);
			return false;
		}

		/** @brief Preserve an observed cancellation instead of reporting an I/O failure. */
		bool failUnlessCancelled() noexcept {
			return cancelObserved.load() ? false : fail();
		}

		/** @brief Publish completion only after a successful flush or verification. */
		void complete() noexcept {
			progress.store(100);
			completed.store(true);
		}


		/**
		 * @brief Creates a progress row with zeroed counters and unset result flags.
		 *
		 * @param filename Display name of the source image.
		 * @param device Target device path.
		 * @param totalSize Formatted source image size.
		 * @param sourcePath Full path of the source image.
		 */
		ProgressInfo(std::string filename, std::string device, std::string totalSize,
			std::string sourcePath);

		/**
		 * @brief Moves metadata and copies current atomic values by individual loads.
		 */
		ProgressInfo(ProgressInfo&& other) noexcept;

		/**
		 * @brief Replaces metadata and atomic values; not for concurrent use on active rows.
		 */
		ProgressInfo& operator=(ProgressInfo&& other) noexcept;

		/**
		 * Disable copying because atomics are not copyable.
		 */
		/**
		 * @brief Disallow copy construction of this ProgressInfo instance.
		 */
		ProgressInfo(const ProgressInfo&) = delete;

		/**
		 * @brief Disallow copy assignment of this ProgressInfo instance.
		 */
		ProgressInfo& operator=(const ProgressInfo&) = delete;
	};

	/**
	 * @brief Completion-tracking state shared between pooled write tasks and the UI.
	 *
	 * Holds the counters, mutex and condition variable that pooled write tasks
	 * update and that the display thread and the main thread wait on. It is owned
	 * through a @c std::shared_ptr that every task captures by value, so it stays
	 * alive for tasks that outlive @ref performWriteOperation after cancellation
	 * (a task must never reference these members from the function's stack).
	 *
	 * Neither copyable nor movable, because it contains atomics, a mutex and a
	 * condition variable.
	 */
	struct WriteSync {
		/**
		 * @brief Latched cancellation for this batch.
		 */
		std::stop_source cancellation;

		/**
		 * @brief Successful tasks.
		 */
		std::atomic<std::size_t> completedTasks{0};

		/**
		 * @brief Tasks that have finished or skipped the writer.
		 */
		std::atomic<std::size_t> finishedTasks{0};

		/**
		 * @brief Synchronizes condition-variable waits.
		 */
		std::mutex mutex;

		/**
		 * @brief Wakes waiters when task state changes.
		 */
		std::condition_variable cv;
	};
}
