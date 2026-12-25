// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file convert.cpp
 * @brief Batch conversion driver for disk-image → ISO workflows.
 */

module isocmd.common.ops.conversion.convert;

import std;
import isocmd.common.ops.opResults;
import isocmd.common.threadpool.workerGroup;
import isocmd.common.threadpool.threadpool;
import isocmd.common.platform.fileOwnership;
import isocmd.common.converters.api;
import isocmd.common.converters.shared.imageFormat;
import isocmd.common.platform.posix;
import isocmd.common.infra.cancellation;
import isocmd.common.search.backend.imageCacheStore;
import isocmd.common.ui.display.themes;
import isocmd.common.ui.display.sourcePath;
import isocmd.common.util.stringManipulation;
import isocmd.common.converters.daa2iso;
import isocmd.common.converters.mdf2iso;

namespace {
	/**
	 * @brief Keep the converter and cache for each format together.
	 */
	struct Backend {
		decltype(&convertCcdToIso) convert;
		ImageFormat cache;
	};

	/**
	 * @brief Resolve once per batch, retaining the CCD fallback for unknown formats.
	 */
	Backend backendFor(ImageFormat format) {
		using Kind = ImageFormat;
		switch (format) {
			case ImageFormat::Mdf: return {convertMdfToIso, Kind::Mdf};
			case ImageFormat::Nrg: return {convertNrgToIso, Kind::Nrg};
			case ImageFormat::Daa: return {convertDaaToIso, Kind::Daa};
			case ImageFormat::Uif: return {convertUifToIso, Kind::Uif};
			case ImageFormat::B5i: return {convertB5iToIso, Kind::B5i};
			case ImageFormat::Cdi: return {convertCdiToIso, Kind::Cdi};
			case ImageFormat::Pdi: return {convertPdiToIso, Kind::Pdi};
			default: return {convertCcdToIso, Kind::Ccd};
		}
	}

	/**
	 * @brief Maps a filename's extension to its uppercase image type.
	 *
	 * @param fileNameOnly Filename (including extension) to inspect.
	 * @return A view into static storage, or "Image" for an unknown extension.
	 */
	std::string_view getFileType(std::string_view fileNameOnly) {
		const auto dotPos = fileNameOnly.find_last_of('.');
		if (dotPos == std::string_view::npos) {
			return "Image";
		}
		const auto ext = fileNameOnly.substr(dotPos + 1);
		static constexpr std::pair<std::string_view, std::string_view> types[] = {
			{"bin", "BIN"}, {"img", "IMG"}, {"mdf", "MDF"}, {"nrg", "NRG"},
			{"daa", "DAA"}, {"gbi", "GBI"}, {"uif", "UIF"}, {"b5i", "B5I"},
			{"bwi", "BWI"}, {"cdi", "CDI"}, {"pdi", "PDI"}
		};
		const auto matches = [ext](std::string_view type) {
			return std::ranges::equal(ext, type, [](char a, char b) {
				return std::tolower(static_cast<unsigned char>(a)) == b;
			});
		};
		const auto it = std::ranges::find_if(types, matches, &std::pair<std::string_view, std::string_view>::first);
		return it != std::end(types) ? it->second : std::string_view{"Image"};
	}

	/**
	 * @brief Derives the destination ISO path from a source image path.
	 *
	 * Replaces the extension separator with an underscore and appends `.iso`,
	 * preserving the original extension's case (e.g. game.cdi -> game_cdi.iso).
	 * Paths without a filename extension receive `.iso` appended verbatim.
	 *
	 * @param inputPath Source image path.
	 * @return The corresponding `.iso` path. The caller is responsible for
	 *         checking that it does not already exist.
	 */
	std::string deriveOutputPath(const std::string& inputPath) {
		std::string outputPath = inputPath;
		const auto dotPos = outputPath.find_last_of('.');
		const auto slashPos = outputPath.find_last_of('/');
		if (dotPos != std::string::npos &&
			(slashPos == std::string::npos || dotPos > slashPos)) {
			outputPath[dotPos] = '_';
		}
		outputPath.append(".iso");
		return outputPath;
	}

	/**
	 * @brief Own the message buffers and immutable options for one conversion batch.
	 */
	class ConversionBatch {
	public:
		/**
		 * @brief Resolve ownership and presentation before processing the first file.
		 */
		ConversionBatch(const ConversionBatchData& data, ImageFormat mode)
			: batch(data), backend(backendFor(mode)) {}

		/**
		 * @brief Validate one source and only clean up outputs after backend dispatch.
		 */
		void process(const std::string& input) {
			const auto [dir, name] = extractDirectoryAndFilename(input, "conversions");
			const auto display = buildDisplaySrc(dir, name);
			if (GlobalState::g_operationCancelled.load(std::memory_order_relaxed)) {
				return cancel(display);
			}

			if (!std::filesystem::exists(input)) {
				imageCaches.erasePath(backend.cache, input);
				return fail(display, "MissingFile", themes.missingLabel);
			}
			if (!std::ifstream(input)) {
				return fail(display, "NoAccess", themes.errLabel);
			}

			const auto output = deriveOutputPath(input);
			std::error_code ec;
			const auto status = std::filesystem::symlink_status(output, ec);
			if (std::filesystem::exists(status)) {
				if (std::filesystem::is_regular_file(status)) {
					collect(output);
				}
				return skip(display);
			}
			if (status.type() != std::filesystem::file_type::not_found) {
				return fail(display, "Failed", themes.errLabel);
			}
			if (GlobalState::g_operationCancelled.load(std::memory_order_relaxed)) {
				return cancel(display);
			}

			std::atomic<bool> cancelled{false};
			if (backend.convert(input, output, batch.completedBytes, &cancelled)) {
				return success(output, getFileType(name));
			}

			if (std::filesystem::exists(output)) {
				std::filesystem::remove(output);
			}
			if (cancelled.load(std::memory_order_relaxed)) {
				return cancel(display);
			}
			fail(display, "Failed", themes.errLabel);
		}

		BatchReporter results;

	private:
		const ConversionBatchData& batch;
		const Backend backend;
		const ConversionThemeStrings themes = getConversionThemeStrings();
		const std::pair<posix::uid_t, posix::gid_t> owner = invokingOwner();

		/**
		 * @brief Register a successful output or an existing regular ISO for import.
		 */
		void collect(const std::string& output) const {
			if (!batch.importableOutputPaths || !batch.outPathsMutex) {
				return;
			}
			std::lock_guard lock(*batch.outPathsMutex);
			batch.importableOutputPaths->push_back(output);
		}

		/**
		 * @brief Buffer one colored result and update the corresponding task count.
		 */
		void record(std::vector<std::string>& messages, std::atomic<std::size_t>* counter,
			std::initializer_list<std::string_view> parts) {
			auto& message = messages.emplace_back();
			std::size_t length = UI::Palette::BoldReset.size();
			for (auto part : parts) {
				length += part.size();
			}
			message.reserve(length);
			appendText(message, parts);
			message.append(UI::Palette::BoldReset);
			counter->fetch_add(1, std::memory_order_acq_rel);
			if (messages.size() >= results.batchLimit()) {
				results.flush();
			}
		}

		/**
		 * @brief Report a source, destination or backend failure.
		 */
		void fail(std::string_view path, std::string_view reason, std::string_view reasonColor) {
			record(results.failed, batch.failedTasks, {themes.errLabel, "✗ ", themes.errPath, path,
				themes.okLabel, ": ", reasonColor, reason});
		}

		/**
		 * @brief Count observed cancellations as a subset of failures.
		 */
		void cancel(std::string_view path) {
			if (batch.cancelledTasks) {
				batch.cancelledTasks->fetch_add(1, std::memory_order_relaxed);
			}
			fail(path, "Cancelled", themes.errLabel);
		}

		/**
		 * @brief Report a destination conflict without replacing the entry.
		 */
		void skip(std::string_view path) {
			record(results.skipped, batch.skippedTasks, {themes.skipLabel, "– ", themes.skipPath, path,
				themes.okLabel, ": ", themes.skipLabel, "ISOalrExists"});
		}

		/**
		 * @brief Restore ownership, register the output and report its source type.
		 */
		void success(const std::string& output, std::string_view type) {
			const auto& [uid, gid] = owner;
			[[maybe_unused]] int ret = posix::chown(output.c_str(), uid, gid);
			collect(output);
			record(results.completed, batch.completedTasks, {themes.okPath, "✓ ", themes.okPath,
				output, themes.okLabel, ": ", type, " → ISO"});
		}
	};
} // namespace

/**
 * @brief Borrow the input paths for the duration of a batch, including single-file jobs.
 */
static void convertToISO(std::span<const std::string> paths, ImageFormat mode,
	const ConversionBatchData& data) {
	ConversionBatch batch(data, mode);
	for (const auto& input : paths) {
		batch.process(input);
	}
	batch.results.flush();
}

/**
 * @brief Convert a batch of source images using one selected backend.
 *
 * Iterates over @p imageFiles, performing per-file validation (existence and
 * basic readability), skipping jobs whose destination ISO already exists,
 * dispatching to the backend selected by @p mode, and aggregating
 * success/failure/skip messages in a thread-safe manner. New and existing regular ISO output
 * paths are optionally collected for downstream database indexing.
 *
 * The iteration is cooperative with cancellation: when
 * `GlobalState::g_operationCancelled` is set, remaining jobs are recorded as
 * cancelled without starting conversion, then buffered messages are flushed.
 *
 * - @p imageFiles              Source image paths to convert.
 * - @p mode                    Selects the conversion backend through @c ImageFormat.
 * - @p batchData               Caller-owned counters and optional output collection:
 *                                - @c completedBytes: optional; may be @c nullptr.
 *                                - @c completedTasks: incremented per success; must
 *                                  be non-null.
 *                                - @c skippedTasks: incremented per skip; must
 *                                  be non-null.
 *                                - @c failedTasks: incremented per failure; must
 *                                  be non-null.
 *                                - @c cancelledTasks: optional count of cancelled failures.
 *                                - @c importableOutputPaths: optional sink for
 *                                  new or existing regular ISO paths; when non-null,
 *                                  @c outPathsMutex must also be non-null.
 *                                - @c outPathsMutex: guards @c importableOutputPaths.
 *
 * @warning Every pointer in @p batchData must reference objects whose lifetime
 *          exceeds this call. Null pointers for the required atomics are
 *          undefined behavior.
 *
 * @note Safe to invoke concurrently for distinct batches provided the shared
 *       counters/mutex semantics are respected; the global verbose sets are
 *       internally locked.
 */
void convertToISO(
	const std::vector<std::string>& imageFiles,
	ImageFormat mode,
	const ConversionBatchData& batchData) {
	convertToISO(std::span{imageFiles}, mode, batchData);
}

/**
 * @brief Distribute planned conversions across the configured worker limit.
 */
void runConvertWorkers(const std::vector<ConversionTask>& tasks, std::size_t workers,
	OperationBatchResults& r, std::vector<std::string>& outputs) {
	auto& pool = getStaticThreadPool();
	std::mutex mutex;
	const ConversionBatchData data{&r.completedBytes, &r.completedTasks, &r.failedTasks,
		&r.skippedTasks,   &outputs,          &mutex,
		&r.cancelledTasks};
	std::atomic<std::size_t> next{0};
	WorkerGroup<void> jobs(pool, workers);
	for (std::size_t t = 0; t < workers; ++t) {
		jobs.submit([&] {
			// Keep dispatching after cancellation so the converter accounts for every item.
			for (;;) {
				const auto i = next.fetch_add(1);
				if (i >= tasks.size()) {
					break;
				}
				const auto& task = tasks[i];
				convertToISO(std::span{&task.path, 1}, task.kind, data);
			}
		});
	}
	jobs.wait();
}
