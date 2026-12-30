// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file task.cpp
 * @brief USB write task metadata, cancellation and progress state.
 */

module isocmd.backend.write2usb.state.task;

import std;
import isocmd.backend.infra.cancellation;
import isocmd.backend.units.size;
import isocmd.backend.platform.posix;

/** @brief Security: 10 — Compare device size and optional disk generation on the same descriptor. */
bool TargetSnapshot::matches(int fd, std::uint64_t minimum) const {
	posix::Stat st{};
	if (posix::fstat(fd, &st) != 0 || !posix::isBlock(st.st_mode)) {
		return false;
	}
	std::uint64_t bytes = 0;
	if ((capacity || minimum) && (posix::ioctl(fd, posix::kBLKGETSIZE64, &bytes) != 0 ||
		bytes < minimum || (capacity && bytes != capacity))) {
		return false;
	}
	std::uint64_t current = 0;
	return !sequence || (posix::ioctl(fd, posix::kBLKGETDISKSEQ, &current) == 0 && current == *sequence);
}

/** @brief Combine the source path and byte count with their display forms. */
IsoInfo makeIsoInfo(const std::string& path, const std::filesystem::path& fsPath, std::uint64_t size) {
	return {path, fsPath.filename().string(), size, formatFileSize(size)};
}

/**
 * @brief Checks whether immediate or latched USB write cancellation is requested.
 * - @p token Batch stop token; an empty token leaves only the global flag check.
 * @return true if either cancellation source requests a stop.
 */
bool isUsbWriteCancelled(const std::stop_token& token) noexcept {
	// Read the UI flag first: observing its reset must not be followed by
	// a stale pre-latch token check.
	return GlobalState::g_operationCancelled.load() || token.stop_requested();
}

/**
 * @brief Records a cancellation request actually observed by the worker.
 *
 * @param token Batch stop token.
 * @param observed Optional flag recording observed cancellation.
 * @return true if cancellation is requested, otherwise false.
 */
bool observeUsbWriteCancellation(const std::stop_token& token, std::atomic<bool>* observed) noexcept {
	if (!isUsbWriteCancelled(token)) {
		return false;
	}
	if (observed) {
		observed->store(true, std::memory_order_relaxed);
	}
	return true;
}

/**
 * @brief Constructs a progress row with initial task identity and default telemetry.
 *
 * @param filename Display name of the source image.
 * @param device Target device path.
 * @param totalSize Formatted source image size.
 * @param sourcePath Full path of the source image.
 */
ProgressInfo::ProgressInfo(std::string filename, std::string device, std::string totalSize,
	std::string sourcePath)
	: filename(std::move(filename)),
	  device(std::move(device)),
	  totalSize(std::move(totalSize)),
	  sourcePath(std::move(sourcePath)) {}

/**
 * @brief Move-constructs a progress row, transferring metadata and loading atomic values.
 *
 * @param other Source progress row.
 * @note Atomic values are loaded individually, not as a coherent snapshot.
 *       Active rows must remain at stable addresses while workers use them.
 */
ProgressInfo::ProgressInfo(ProgressInfo&& other) noexcept
	: filename(std::move(other.filename)),
	  device(std::move(other.device)),
	  totalSize(std::move(other.totalSize)),
	  sourcePath(std::move(other.sourcePath)),
	  cancelToken(std::move(other.cancelToken)),
	  bufferedWrites(other.bufferedWrites),
	  target(other.target),
	  verifyRequested(other.verifyRequested),
	  verificationUnavailable(other.verificationUnavailable.load()),
	  verifying(other.verifying.load()),
	  bytesVerified(other.bytesVerified.load()),
	  readbackComplete(other.readbackComplete.load()),
	  writeCompleted(other.writeCompleted.load()),
	  completed(other.completed.load()),
	  cancelObserved(other.cancelObserved.load()),
	  failed(other.failed.load()),
	  bytesWritten(other.bytesWritten.load()),
	  progress(other.progress.load()),
	  speed(other.speed.load()),
	  verificationSpeed(other.verificationSpeed.load()) {}

/**
 * @brief Move-assigns task metadata and individually copies atomic telemetry values.
 *
 * @param other Source progress row.
 * @return Reference to this progress row.
 * @note Handles self-assignment; not intended for concurrent use on active rows.
 */
ProgressInfo& ProgressInfo::operator=(ProgressInfo&& other) noexcept {
	if (this != &other) {
		// Reuse the noexcept move constructor for the complete telemetry snapshot.
		std::destroy_at(this);
		std::construct_at(this, std::move(other));
	}
	return *this;
}
