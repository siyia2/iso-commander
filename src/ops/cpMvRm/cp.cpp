// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cp.cpp
 * @brief File copying and destination handling.
 */

module isocmd.ops.cpMvRm.cpMvRm;

import std;

import isocmd.core.cancellation;
import isocmd.platform.posix;

namespace {

	constexpr std::size_t bufferSize = 4 * 1024 * 1024;

	/**
	 * @brief Check cancellation before opening the source and between chunks.
	 */
	bool copyCancelled() {
		return GlobalState::g_operationCancelled.load(std::memory_order_acquire);
	}

	/**
	 * @brief Create a sibling exclusively, even during overwrite. The clock
	 * supplies candidate names only. Exclusive creation determines ownership.
	 */
	fs::path openCopyTemp(std::ofstream& output, const fs::path& directory) {
		auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
		for (int attempt = 0; attempt < 16; ++attempt) {
			auto path = directory / (".isocmd-" + std::to_string(suffix++) + ".part");
			output.open(path, std::ios::binary | std::ios::noreplace);
			if (output) return path;
			if (posix::error() != static_cast<int>(std::errc::file_exists)) break;
		}
		return {};
	}

	/**
	 * @brief Reject read errors and verify the expected byte count when available.
	 */
	std::error_code copyContents(std::ifstream& source, std::ofstream& output, char* buffer,
		const fs::path& path, std::atomic<std::size_t>* progress) {
		std::error_code sizeError;
		const auto expected = fs::file_size(path, sizeError);
		std::uintmax_t copied = 0;
		const auto ioError = std::make_error_code(std::errc::io_error);
		while (!copyCancelled()) {
			source.read(buffer, bufferSize);
			const auto bytes = source.gcount();
			if (source.bad()) return ioError;
			if (!bytes) break;
			if (!output.write(buffer, bytes)) return ioError;
			copied += bytes;
			if (progress) progress->fetch_add(bytes, std::memory_order_relaxed);
		}
		if (copyCancelled()) return std::make_error_code(std::errc::operation_canceled);
		if (!sizeError && copied != expected) return ioError;
		return {};
	}
} // namespace

/**
 * @brief Publish the temporary file only after a complete transfer and successful close.
 * A failed open never gives us ownership of an existing partial file.
 */
bool bufferedCopyWithProgress(const fs::path& src, const fs::path& dst,
	std::atomic<std::size_t>* completedBytes, std::error_code& ec) {
	if (copyCancelled()) {
		ec = std::make_error_code(std::errc::operation_canceled);
		return false;
	}
	auto inputBuffer = std::make_unique_for_overwrite<char[]>(bufferSize);
	auto outputBuffer = std::make_unique_for_overwrite<char[]>(bufferSize);
	std::ifstream input;
	input.rdbuf()->pubsetbuf(inputBuffer.get(), bufferSize);
	input.open(src, std::ios::binary);
	if (!input) {
		ec = std::make_error_code(std::errc::no_such_file_or_directory);
		return false;
	}

	std::ofstream output;
	output.rdbuf()->pubsetbuf(outputBuffer.get(), bufferSize);
	const auto tmp = openCopyTemp(output, dst.parent_path());
	if (tmp.empty()) {
		ec = std::make_error_code(std::errc::permission_denied);
		return false;
	}
	auto failure = copyContents(input, output, inputBuffer.get(), src, completedBytes);
	output.close();
	if (!failure && !output) failure = std::make_error_code(std::errc::io_error);
	if (!failure) fs::rename(tmp, dst, failure);
	if (!failure) return true;
	ec = failure;
	std::error_code ignored;
	fs::remove(tmp, ignored);
	return false;
}

/**
 * @brief Buffered copy to a single destination, with reporting and ownership.
 *
 * Performs a buffered copy from @p paths.srcPath to @p paths.destPath. Used
 * for plain copies ("copying") and for destinations of a multi-destination
 * move ("moving") that cannot use the final rename. It does not attempt a fast rename and does not delete the
 * source. Source cleanup for multi-destination moves is handled by the caller
 * once at least one copy succeeds.
 *
 * Ownership of the destination file is changed to the real user on success.
 *
 * @param ctx  Operation context for reporting, counters, and ownership.
 * @param paths Source/destination paths and display strings.
 * @return True if the copy succeeded, false otherwise.
 */
bool performBufferedCopyOperation(OperationContext& ctx, const TransferPaths& paths) {
	std::error_code ec;
	const bool copied = bufferedCopyWithProgress(paths.srcPath, paths.destPath, ctx.completedBytes, ec);
	return logOperationResult(ctx, paths, copied, ec);
}
