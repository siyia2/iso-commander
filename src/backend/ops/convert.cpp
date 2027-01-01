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

	/** @brief Preserve the actual suffix in diagnostics, including IMG, BWI and GBI aliases. */
	std::string getFileType(std::string_view name) {
		const auto dot = name.find_last_of('.');
		char key[3];
		if (dot == std::string_view::npos || !conversionFormat(imageSuffixKey(name.substr(dot + 1), key))) {
			return "Image";
		}
		for (char& ch : key) {
			if (ch >= 'a' && ch <= 'z') {
				ch -= 'a' - 'A';
			}
		}
		return {key, sizeof(key)};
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
		ConversionBatch(const ConversionBatchData& data, ImageFormat mode)
			: batch(data), backend(backendFor(mode)) {}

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
				return success(output, batch.silentMode ? std::string{} : getFileType(name));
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
			if (!backend.convert(input, path, &batch.results.completedBytes, &cancelled)) {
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
			std::lock_guard lock(batch.outPathsMutex);
			batch.importableOutputPaths.push_back(output);
		}

		/** @brief Buffer one semantic result and update the corresponding task count. */
		void record(diagnostics::ConversionOutcome outcome, diagnostics::Error error,
			std::string_view path, std::atomic<std::size_t>& counter, std::string_view type = {}) {
			if (batch.silentMode) {
				counter.fetch_add(1, std::memory_order_acq_rel);
				return;
			}
			records.push_back({outcome, error, std::string(path), std::string(type)});
			counter.fetch_add(1, std::memory_order_acq_rel);
			if (++categoryCounts[static_cast<std::size_t>(outcome)] >= 50) {
				flush();
			}
		}

		/** @brief Report a source, destination or backend failure. */
		void fail(std::string_view path, diagnostics::Error error) {
			record(diagnostics::ConversionOutcome::Failed, error, path, batch.results.failedTasks);
		}

		/**
		 * @brief Count observed cancellations as a subset of failures.
		 */
		void cancel(std::string_view path) {
			batch.results.cancelledTasks.fetch_add(1, std::memory_order_relaxed);
			fail(path, diagnostics::Error::Cancelled);
		}

		/**
		 * @brief Report a destination conflict without replacing the entry.
		 */
		void skip(std::string_view path) {
			record(diagnostics::ConversionOutcome::Skipped, diagnostics::Error::Exists, path, batch.results.skippedTasks);
		}

		/**
		 * @brief Register the output and report its source type.
		 */
		void success(const std::string& output, std::string_view type) {
			collect(output);
			record(diagnostics::ConversionOutcome::Completed, diagnostics::Error::None, output, batch.results.completedTasks, type);
		}
	};
} // namespace

void convertToISO(const std::vector<std::string>& paths, ImageFormat mode,
	const ConversionBatchData& data) {
	ConversionBatch batch(data, mode);
	for (const auto& input : paths) {
		batch.process(input);
	}
	batch.flush();
}

void runConvertWorkers(const std::vector<ConversionTask>& tasks, std::size_t workers,
	OperationBatchResults& r, std::vector<std::string>& outputs, bool silentMode) {
	auto& pool = getStaticThreadPool();
	std::mutex mutex;
	const ConversionBatchData data{r, outputs, mutex, silentMode};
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
				ConversionBatch batch(data, task.kind);
				batch.process(task.path);
				batch.flush();
			}
		});
	}
	jobs.wait();
}
