// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file cancellation.cpp
 * @brief Cancels each converter while it is running, at its first progress report.
 */

#include <csignal>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>
#include "../common/testHarness.h"

import isocmd.backend.converters.api;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.ops.convert;
import isocmd.backend.ops.shared.results;
import isocmd.backend.converters.daa2iso;
import isocmd.backend.converters.mdf2iso;
import isocmd.backend.infra.cancellation;

#include "fixtures.h"

namespace isocmd_tests {
	namespace {
		/**
		 * The progress counter lives alone on a read-only page. The converter's first
		 * update faults; the handler requests cancellation, unprotects the page and
		 * returns so the update is retried. No production hook, thread or timing is needed.
		 */
		class CancelOnProgress {
		public:
			std::atomic<std::size_t>* counter = nullptr;

			CancelOnProgress() : size_(static_cast<std::size_t>(::sysconf(_SC_PAGESIZE))) {
				page_ = ::mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
				CHECK(page_ != MAP_FAILED);
				counter = new (page_) std::atomic<std::size_t>{0};
				struct sigaction action{};
				action.sa_sigaction = &handle;
				action.sa_flags = SA_SIGINFO;
				::sigemptyset(&action.sa_mask);
				if (::mprotect(page_, size_, PROT_READ) != 0 ||
					::sigaction(SIGSEGV, &action, &previous_) != 0) {
					::munmap(page_, size_);
					throw std::runtime_error("cannot arm converter cancellation trap");
				}
				active_ = this;
				triggered_ = 0;
			}

			~CancelOnProgress() {
				active_ = nullptr;
				::sigaction(SIGSEGV, &previous_, nullptr);
				::munmap(page_, size_);
				GlobalState::g_operationCancelled.store(false);
			}

			CancelOnProgress(const CancelOnProgress&) = delete;
			CancelOnProgress& operator=(const CancelOnProgress&) = delete;

			static bool triggered() { return triggered_ != 0; }

		private:
			static void handle(int, siginfo_t* info, void*) {
				auto* self = active_.load();
				const auto address = reinterpret_cast<std::uintptr_t>(info->si_addr);
				const auto begin = self ? reinterpret_cast<std::uintptr_t>(self->page_) : 0;
				if (!self || address < begin || address >= begin + self->size_) {
					// A genuine crash: restore the default action and fault again.
					std::signal(SIGSEGV, SIG_DFL);
					return;
				}
				GlobalState::g_operationCancelled.store(true);
				triggered_ = 1;
				if (::mprotect(self->page_, self->size_, PROT_READ | PROT_WRITE) != 0) {
					// Returning would retry the same fault indefinitely.
					constexpr char message[] = "converter cancellation: cannot restore progress page\n";
					::write(STDERR_FILENO, message, sizeof(message) - 1);
					::_exit(1);
				}
			}

			static_assert(std::atomic<CancelOnProgress*>::is_always_lock_free);
			static_assert(std::atomic<bool>::is_always_lock_free);
			static inline std::atomic<CancelOnProgress*> active_{nullptr};
			static inline volatile std::sig_atomic_t triggered_ = 0;
			std::size_t size_;
			void* page_ = nullptr;
			struct sigaction previous_{};
		};

		volatile std::sig_atomic_t limitHit = 0;

		/** @brief Exercise actual stream writes and batch cleanup with a limit confined to the child. */
		bool limitedConversion(const fs::path& input) {
			const auto format = conversionFormat(input.extension().string().substr(1));
			const rlimit limit{1024, 1024};
			if (!format || std::signal(SIGXFSZ, [](int) { limitHit = 1; }) == SIG_ERR ||
				::setrlimit(RLIMIT_FSIZE, &limit) != 0) {
				return false;
			}
			std::vector<std::string> outputs;
			std::mutex mutex;
			OperationBatchResults counts;
			const ConversionBatchData data{&counts.completedBytes, &counts.completedTasks, &counts.failedTasks,
				&counts.skippedTasks, &outputs, &mutex, &counts.cancelledTasks, true};
			convertToISO({input.string()}, *format, data);
			return limitHit && counts.failedTasks == 1 && !counts.completedTasks && !counts.cancelledTasks &&
				!counts.skippedTasks && outputs.empty();
		}

		/** @brief Require a real output failure with no leftover files or imports. */
		void outputFailure(const fs::path& input) {
			const auto output = input.parent_path() / (input.stem().string() + "_" + input.extension().string().substr(1) + ".iso");
			CHECK(!fs::exists(output));
			const auto child = posix::fork();
			CHECK(child >= 0);
			if (!child) {
				posix::_exit(limitedConversion(input) ? 0 : 1);
			}
			int status = 0;
			CHECK(posix::waitpid(child, &status, 0) == child);
			if (!posix::exited(status) || posix::exitStatus(status) != 0 || fs::exists(output)) {
				throw std::runtime_error("output failure recovery: " + input.filename().string());
			}
		}

		using Convert = bool (*)(const std::string&, const std::string&,
			std::atomic<std::size_t>*, std::atomic<bool>*);

		/** @brief Cancel mid-stream, check cleanup, then check that a retry is complete. */
		void cancelMidStream(std::string_view name, Convert convert, const fs::path& input,
			const fs::path& output, const std::string& expected) {
			const auto source = readFile(input);
			fs::remove(output);
			GlobalState::g_operationCancelled = false;
			outputFailure(input);
			CHECK(readFile(input) == source);
			for (int attempt = 0; attempt < 2; ++attempt) {
				CancelOnProgress trap;
				std::atomic<bool> observed{false};
				const bool converted = convert(input.string(), output.string(), trap.counter, &observed);
				const auto done = trap.counter->load();
				if (!trap.triggered() || converted || !observed || fs::exists(output) ||
					done == 0 || done >= expected.size()) {
					throw std::runtime_error(std::format(
						"{}: triggered={} converted={} observed={} outputLeft={} progress={}/{}",
						name, trap.triggered(), converted, observed.load(), fs::exists(output), done, expected.size()));
				}
			}
			CHECK(readFile(input) == source);
			std::atomic<std::size_t> completed{0};
			CHECK(convert(input.string(), output.string(), &completed, nullptr));
			CHECK(readFile(output) == expected && completed.load() == expected.size());
			fs::remove(output);
		}

		/** @brief Raw 2352-byte Mode 1 sectors with the payload at byte 16. */
		std::string rawSectors(const std::string& payload) {
			const auto count = payload.size() / 2048;
			std::string image(count * 2352, '\0');
			for (std::size_t i = 0; i < count; ++i) {
				image.replace(i * 2352, 12, mdfSync);
				image[i * 2352 + 15] = 1;
				image.replace(i * 2352 + 16, 2048, payload, i * 2048, 2048);
			}
			return image;
		}

		/** @brief Give the payload an ISO 9660 primary volume descriptor of its own size. */
		std::string isoPayload(std::size_t sectors) {
			auto payload = repeatPayload("cancel-me-mid-stream", sectors * 2048);
			const auto pvd = 16 * 2048;
			payload.replace(pvd, 8, "\x01" "CD001\x01\x00", 8);
			payload.replace(pvd + 80, 8, std::string(8, '\0'));
			payload[pvd + 80] = payload[pvd + 87] = static_cast<char>(sectors);
			payload.replace(pvd + 128, 4, "\0\x08\x08\0", 4);
			return payload;
		}
	} // namespace

	/** @brief Active cancellation for every converter format. */
	void conversionCancellation() {
		TempDir tmp;
		const auto out = tmp.path / "out.iso";
		const auto write = [&](std::string_view name, const std::string& bytes) {
			const auto path = tmp.path / name;
			writeFile(path, bytes);
			return path;
		};
		// 200 sectors span several 64-sector batches and still fit one volume-size byte.
		const auto payload = isoPayload(200);
		const auto raw = rawSectors(payload);

		cancelMidStream("CCD", &convertCcdToIso, write("disc.img", raw), out, payload);

		// MDF recognises its layout from the sync pattern of a 2352-byte stream.
		cancelMidStream("MDF", &convertMdfToIso, write("disc.mdf", raw), out, payload);

		// NRG copies in 1 MiB blocks.
		const auto large = repeatPayload("nrg-cancel-payload", 3 * 1024 * 1024);
		cancelMidStream("NRG", &convertNrgToIso,
			write("disc.nrg", makeNrgFixture(large, 0, true, true)), out, large);

		// Type 1 chunks of exactly 16 KiB are stored raw.
		const std::vector<std::pair<std::string, unsigned>> chunks{
			{std::string(16384, 'a'), 1}, {std::string(16384, 'b'), 1}, {std::string(16384, 'c'), 1}};
		const auto daaPayload = chunks[0].first + chunks[1].first + chunks[2].first;
		cancelMidStream("DAA", &convertDaaToIso,
			write("disc.daa", makeDaaFixture(true, false, chunks, daaPayload.size())), out, daaPayload);
		cancelMidStream("GBI", &convertDaaToIso,
			write("disc.gbi", makeDaaFixture(true, true, chunks, daaPayload.size())), out, daaPayload);

		// Use the same independently specified bytes as the UIF fixture regression.
		const auto uif = write("disc.uif", makeUifFixture(4, false));
		const auto uifExpected = std::string(100, 'A') + std::string(4096 - 100, '\0') + std::string(123, 'B');
		cancelMidStream("UIF", &convertUifToIso, uif, out, uifExpected);

		// BlindWrite: a marker at 2336 and a raw sync at 2352; B5I has a 150-sector pregap.
		for (const bool b5i : {true, false}) {
			const std::size_t skip = b5i ? 150 : 0;
			auto image = std::string(skip * 2352, '\0') + raw;
			for (std::size_t i = 0; i < skip; ++i) {
				image.replace(i * 2352, 12, mdfSync);
				image[i * 2352 + 15] = 1;
			}
			image.replace(2336, 16, b5i ? std::string_view("\0\0\0\0\0\0\0\0\0\0\0\x90\0\x48\0\xd8", 16)
			                            : std::string_view("\0\0\0\0\0\0\0\0\0\0\0\x90\0\xc1\0\x12", 16));
			image[2352 + 13] = b5i ? 0 : 2;
			image[2352 + 14] = 1;
			cancelMidStream(b5i ? "B5I" : "BWI", &convertB5iToIso,
				write(b5i ? "disc.b5i" : "disc.bwi", image), out, payload);
		}

		auto cdi = std::string(150 * 2352, '\0') + raw;
		for (std::size_t i = 0; i < 150; ++i) {
			cdi.replace(i * 2352, 12, mdfSync);
			cdi[i * 2352 + 15] = 1;
		}
		cancelMidStream("CDI", &convertCdiToIso, write("disc.cdi", cdi), out, payload);

		auto pdi = std::string("TTAFMPVOBCDIMG\x01\x00", 16);
		pdi.resize(304, '\0');
		pdi += payload;
		cancelMidStream("PDI", &convertPdiToIso, write("disc.pdi", pdi), out, payload);
	}
} // namespace isocmd_tests
