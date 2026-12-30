// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file convert.cpp
 * @brief Batch conversion driver for disk-image → ISO workflows.
 */

module isocmd.backend.ops.convert;

import std;
import isocmd.backend.ops.shared.results;
import isocmd.backend.threadpool.workerGroup;
import isocmd.backend.threadpool.threadpool;
import isocmd.backend.platform.fileOwnership;
import isocmd.backend.converters.api;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.platform.posix;
import isocmd.backend.infra.cancellation;
import isocmd.backend.search.images.cache;
import isocmd.backend.search.images.discovery;
import isocmd.backend.ops.shared.diagnostics;
import isocmd.backend.converters.daa2iso;
import isocmd.backend.converters.mdf2iso;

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
			{"cue", "CUE"}, {"ccd", "CCD"}, {"mds", "MDS"}, {"b5t", "B5T"}, {"bwt", "BWT"},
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
	 * @brief Security: 02 — Keep incomplete images out of the destination namespace.
	 *
	 * Create a private subdirectory beside the output so publication stays on
	 * the same filesystem. Path-based codecs use @c /proc/self/fd through
	 * the open directory descriptor. Cleanup targets the staged file only.
	 * @note The staging directory must belong to the effective user and grant
	 * no permissions to group or others.
	 */
	struct StagedIso {
		int parent = -1;
		int dir = -1;
		std::string folder;

		/** @brief Pin the private directory for both path-based codecs and publication. */
		bool create(const std::filesystem::path& output) {
			auto base = output.parent_path();
			parent = posix::open(base.empty() ? "." : base.c_str(),
				posix::kO_PATH | posix::kO_DIRECTORY | posix::kO_CLOEXEC);
			if (parent < 0) {
				return false;
			}
			auto path = "/proc/self/fd/" + std::to_string(parent) + "/.isocmd-XXXXXX";
			if (!posix::mkdtemp(path.data())) {
				return false;
			}
			folder = std::move(path);
			const int opened = posix::open(folder.c_str(), posix::kO_PATH | posix::kO_DIRECTORY |
				posix::kO_NOFOLLOW | posix::kO_CLOEXEC);
			posix::Stat st{};
			if (opened < 0) {
				return false;
			}
			if (posix::fstat(opened, &st) != 0 || st.st_uid != posix::geteuid() || (st.st_mode & 0077)) {
				posix::close(opened);
				return false;
			}
			dir = opened;
			return true;
		}

		/** @brief Remove only the staged output and release the pinned directories. */
		~StagedIso() {
			if (dir >= 0) {
				posix::unlinkat(dir, "image.iso", 0);
				posix::close(dir);
			}
			if (!folder.empty()) {
				posix::rmdir(folder.c_str());
			}
			if (parent >= 0) {
				posix::close(parent);
			}
		}
	};

	/**
	 * @brief Own the record buffer and immutable options for one conversion batch.
	 */
	class ConversionBatch {
	public:
		/**
		 * @brief Resolve ownership and backend before processing the first file.
		 */
		ConversionBatch(const ConversionBatchData& data, ImageFormat mode,
			std::span<const std::string> members)
			: batch(data), backend(backendFor(mode)), selectedMembers(members) {}

		/**
		 * @brief Validate one source and only clean up outputs after backend dispatch.
		 */
		void process(const std::string& input) {
			const auto name = std::string_view(input).substr(input.find_last_of('/') + 1);
			if (GlobalState::g_operationCancelled.load(std::memory_order_relaxed)) {
				return cancel(input);
			}

			const auto source = std::filesystem::symlink_status(input);
			if (std::filesystem::is_symlink(source)) {
				imageCaches.erasePath(backend.cache, input);
				return fail(input, diagnostics::Error::Failed);
			}
			if (!std::filesystem::exists(source)) {
				imageCaches.erasePath(backend.cache, input);
				return fail(input, diagnostics::Error::MissingFile);
			}
			if (!classifyImagePath(input, nullptr, backend.cache, true)) {
				imageCaches.erasePath(backend.cache, input);
				return fail(input, diagnostics::Error::Failed);
			}
			if (!std::ifstream(input)) {
				return fail(input, diagnostics::Error::NoAccess);
			}

			const auto output = deriveOutputPath(input);
			std::error_code ec;
			const auto status = std::filesystem::symlink_status(output, ec);
			if (std::filesystem::exists(status)) {
				if (std::filesystem::is_regular_file(status)) {
					collect(output);
				}
				return skip(input);
			}
			if (status.type() != std::filesystem::file_type::not_found) {
				return fail(input, diagnostics::Error::Failed);
			}
			if (GlobalState::g_operationCancelled.load(std::memory_order_relaxed)) {
				return cancel(input);
			}

			std::atomic<bool> cancelled{false};
			if (convertStaged(input, output, cancelled)) {
				return success(output, batch.silentMode ? std::string_view{} : getFileType(name));
			}

			if (cancelled.load(std::memory_order_relaxed)) {
				return cancel(input);
			}
			fail(input, diagnostics::Error::Failed);
		}

		/** @brief Publish pending owned records under the shared result lock. */
		void flush() {
			if (!records.empty()) {
				verboseResults.publish(records);
				records.clear();
				categoryCounts.fill(0);
			}
		}

	private:
		const ConversionBatchData& batch;
		const Backend backend;
		const std::span<const std::string> selectedMembers;
		std::vector<diagnostics::ConversionRecord> records;
		std::array<std::size_t, 3> categoryCounts{};
		const std::pair<posix::uid_t, posix::gid_t> owner = invokingOwner();

		/**
		 * @brief Security: 02 — Publish a finished ISO with @c RENAME_NOREPLACE.
		 *
		 * The initial existence check handles ordinary skips. The atomic rename
		 * protects a destination created during conversion. A failed rename leaves
		 * that entry untouched and the staged file is discarded.
		 * @par Security: 03 — Output ownership
		 * Root attempts @c fchown on the opened staged file before publication.
		 * Ownership adjustment is best effort. Never reopen the final name to change its owner.
		 */
		bool convertStaged(const std::string& input, const std::filesystem::path& output,
			std::atomic<bool>& cancelled) const {
			StagedIso stage;
			if (!stage.create(output)) {
				return false;
			}
			const auto path = "/proc/self/fd/" + std::to_string(stage.dir) + "/image.iso";
			if (!backend.convert(input, path, batch.completedBytes, &cancelled)) {
				return false;
			}
			const int fd = posix::openat(stage.dir, "image.iso", posix::kO_RDONLY |
				posix::kO_NOFOLLOW | posix::kO_NONBLOCK | posix::kO_CLOEXEC);
			if (fd < 0) {
				return false;
			}
			if (posix::geteuid() == 0) {
				posix::fchown(fd, owner.first, owner.second);
			}
			posix::close(fd);
			if (GlobalState::g_operationCancelled.load(std::memory_order_relaxed)) {
				cancelled.store(true);
				return false;
			}
			return posix::renameNoReplace(stage.dir, "image.iso", output.filename().c_str(), stage.parent) == 0;
		}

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

		/** @brief Buffer an owned diagnostic row, flushing full outcome groups. */
		void appendRecord(diagnostics::ConversionOutcome outcome, diagnostics::Error error,
			std::string_view path, std::string_view type) {
			records.push_back({outcome, error, std::string(path), std::string(type)});
			if (++categoryCounts[static_cast<std::size_t>(outcome)] >= 50) {
				flush();
			}
		}

		/** @brief Check physical rows when the job validated a descriptor instead. */
		void pruneMissingMembers() const {
			for (const auto& member : selectedMembers) {
				std::error_code ec;
				if (std::filesystem::symlink_status(member, ec).type() == std::filesystem::file_type::not_found) {
					imageCaches.erasePath(backend.cache, member);
				}
			}
		}

		/** @brief Count a logical job once, reporting every selected member for skips/failures. */
		void record(diagnostics::ConversionOutcome outcome, diagnostics::Error error,
			std::string_view path, std::atomic<std::size_t>* counter, std::string_view type = {}) {
			counter->fetch_add(1, std::memory_order_acq_rel);
			if (outcome != diagnostics::ConversionOutcome::Completed && error != diagnostics::Error::Cancelled) {
				pruneMissingMembers();
			}
			if (batch.silentMode) {
				return;
			}
			if (selectedMembers.empty() || outcome == diagnostics::ConversionOutcome::Completed) {
				appendRecord(outcome, error, path, type);
			} else {
				for (const auto& member : selectedMembers) {
					appendRecord(outcome, error, member, type);
				}
			}
		}

		/** @brief Report a source, destination or backend failure. */
		void fail(std::string_view path, diagnostics::Error error) {
			record(diagnostics::ConversionOutcome::Failed, error, path, batch.failedTasks);
		}

		/**
		 * @brief Count observed cancellations as a subset of failures.
		 */
		void cancel(std::string_view path) {
			if (batch.cancelledTasks) {
				batch.cancelledTasks->fetch_add(1, std::memory_order_relaxed);
			}
			fail(path, diagnostics::Error::Cancelled);
		}

		/**
		 * @brief Report a destination conflict without replacing the entry.
		 */
		void skip(std::string_view path) {
			record(diagnostics::ConversionOutcome::Skipped, diagnostics::Error::Exists, path, batch.skippedTasks);
		}

		/**
		 * @brief Register the output and report its source type.
		 */
		void success(const std::string& output, std::string_view type) {
			collect(output);
			record(diagnostics::ConversionOutcome::Completed, diagnostics::Error::None, output, batch.completedTasks, type);
		}
	};
} // namespace

/**
 * @brief Borrow the input paths for the duration of a batch, including single-file jobs.
 */
static void convertToISO(std::span<const std::string> paths, ImageFormat mode,
	const ConversionBatchData& data, std::span<const std::string> selectedMembers = {}) {
	ConversionBatch batch(data, mode, selectedMembers);
	for (const auto& input : paths) {
		batch.process(input);
	}
	batch.flush();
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
	OperationBatchResults& r, std::vector<std::string>& outputs, bool silentMode) {
	auto& pool = getStaticThreadPool();
	std::mutex mutex;
	const ConversionBatchData data{&r.completedBytes, &r.completedTasks, &r.failedTasks,
		&r.skippedTasks,   &outputs,          &mutex,
		&r.cancelledTasks, silentMode};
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
				convertToISO(std::span{&task.path, 1}, task.kind, data, task.selectedMembers);
			}
		});
	}
	jobs.wait();
}
