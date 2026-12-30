// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file ioFaults.cpp
 * @brief Implements scoped syscall fault injection for integration and privileged tests.
 */

#include <fcntl.h>
#include <unistd.h>
#include "ioFaults.h"

namespace isocmd_tests::io_faults {
	namespace {
		std::atomic<Plan*> active{nullptr};

		/**
		 * @brief Match a regular file with the requested access mode whose parent is the scoped directory.
		 */
		bool matchesFile(int fd, const std::string& directory, bool reading) noexcept {
			const int saved = posix::error();
			bool match = false;
			posix::Stat info{};
			const int flags = ::fcntl(fd, F_GETFL);
			if (flags >= 0 && ((flags & O_ACCMODE) == O_RDONLY) == reading && posix::fstat(fd, &info) == 0 &&
				posix::isRegular(info.st_mode)) {
				char link[64] = "/proc/self/fd/";
				char path[4096];
				// Avoid the variadic stdio wrapper in GCC static module builds.
				const auto number = std::to_chars(link + std::strlen(link), link + sizeof link - 1, fd);
				*number.ptr = '\0';
				const auto length = number.ec == std::errc{} ? ::readlink(link, path, sizeof path) : -1;
				if (length > 0) {
					const std::string_view actual(path, static_cast<std::size_t>(length));
					match = actual.substr(0, actual.find_last_of('/')) == directory;
				}
			}
			posix::error() = saved;
			return match;
		}

		/**
		 * @brief Select the next scripted I/O action for the matching descriptor.
		 */
		Step next(Call op, int fd) noexcept {
			auto* plan = active.load(std::memory_order_acquire);
			if (!plan) {
				return {};
			}
			auto& rule = (*plan)[op];
			if (rule.target ? !rule.target->matches(fd) : rule.directory.empty() || !matchesFile(fd, rule.directory, op == Call::Read)) {
				return {};
			}
			{
				const int saved = posix::error();
				rule.descriptorFlags.store(posix::fcntl(fd, F_GETFD), std::memory_order_relaxed);
				posix::error() = saved;
			}
			if (op == Call::Pwrite) {
				const int saved = posix::error();
				rule.statusFlags.store(posix::fcntl(fd, posix::kF_GETFL), std::memory_order_relaxed);
				posix::error() = saved;
			}
			const auto i = rule.calls.fetch_add(1, std::memory_order_relaxed);
			return i < rule.steps.size() ? rule.steps[i] : Step{};
		}

		/**
		 * @brief Record the effect of an intercepted system call.
		 */
		void recordEffect(Call op) noexcept {
			if (auto* plan = active.load(std::memory_order_acquire)) {
				(*plan)[op].effects.fetch_add(1, std::memory_order_relaxed);
			}
		}

		/**
		 * @brief Fetch the next fault action for a data transfer.
		 */
		template<class Invoke>
		posix::ssize_t transferStep(const Step& step, std::size_t count, Invoke invoke) {
			if (step.before) {
				step.before();
			}
			if (step.kind == Kind::Error) { posix::error() = step.error; return -1; }
			if (step.kind == Kind::Zero) {
				return 0;
			}
			if (step.kind == Kind::Short || step.kind == Kind::CancelAfterShort) {
				count = std::min(count, step.bytes);
			}
			const posix::ssize_t result = invoke(count);
			if (step.kind == Kind::CancelAfterShort && result > 0 && step.cancel) {
				step.cancel();
			}
			return result;
		}

		/**
		 * @brief Apply the scripted transfer behavior or delegate to the underlying system call.
		 */
		template<class Invoke>
		posix::ssize_t transfer(Call op, int fd, std::size_t count, Invoke invoke) {
			return transferStep(next(op, fd), count, invoke);
		}
	} // namespace

	/**
	 * @brief Compare a descriptor's filesystem identity with the fixture target.
	 */
	bool Identity::matches(int fd) const noexcept {
		posix::Stat actual{};
		const int saved = posix::error();
		const bool match = posix::fstat(fd, &actual) == 0 && actual.st_dev == value.st_dev &&
			actual.st_ino == value.st_ino && (actual.st_mode & posix::kS_IFMT) == (value.st_mode & posix::kS_IFMT) &&
			actual.st_rdev == value.st_rdev;
		posix::error() = saved;
		return match;
	}

	/**
	 * @brief Install the fault injection plan for the lifetime of this scope.
	 */
	Scope::Scope(Plan& plan) {
		Plan* expected = nullptr;
		if (!active.compare_exchange_strong(expected, &plan)) {
			throw std::logic_error("nested I/O fault injection");
		}
	}

	/**
	 * @brief Restore the previous fault injection state.
	 */
	Scope::~Scope() {
		active.store(nullptr, std::memory_order_release);
	}
} // namespace isocmd_tests::io_faults

/**
 * Separate symbols referenced by --wrap only in integration/privileged test
 * executables. The normal application and its CLI test binary are untouched.
 */
using namespace isocmd_tests::io_faults;
extern "C" {
	/**
	 * @brief Call the unwrapped read implementation from the test shim.
	 */
	posix::ssize_t __real_read(int, void*, std::size_t);

	/**
	 * @brief Call the unwrapped write implementation from the test shim.
	 */
	posix::ssize_t __real_write(int, const void*, std::size_t);

	/**
	 * @brief Call the unwrapped pwrite implementation from the test shim.
	 */
	posix::ssize_t __real_pwrite(int, const void*, std::size_t, posix::off_t);

	/**
	 * @brief Call the unwrapped fsync implementation from the test shim.
	 */
	int __real_fsync(int);

	/**
	 * @brief Call the unwrapped sync_file_range implementation from the test shim.
	 */
	int __real_sync_file_range(int, posix::off_t, posix::off_t, unsigned int);

	/**
	 * @brief Call the unwrapped posix_fallocate implementation from the test shim.
	 */
	int __real_posix_fallocate(int, posix::off_t, posix::off_t);

	/**
	 * @brief Call the unwrapped ftruncate implementation from the test shim.
	 */
	int __real_ftruncate(int, posix::off_t);

	/**
	 * @brief Call the unwrapped close implementation from the test shim.
	 */
	int __real_close(int);

	/**
	 * @brief Intercept read to apply the fixture’s scripted behavior.
	 */
	posix::ssize_t __wrap_read(int fd, void* buf, std::size_t n) {
		const auto step = next(Call::Read, fd);
		const auto result = transferStep(step, n, [&](std::size_t count) { return __real_read(fd, buf, count); });
		if (step.kind == Kind::CorruptRead && result > 0) {
			static_cast<unsigned char*>(buf)[0] ^= 1;
		}
		return result;
	}

	/**
	 * @brief Intercept write to apply the fixture’s scripted behavior.
	 */
	posix::ssize_t __wrap_write(int fd, const void* buf, std::size_t n) {
		const auto step = next(Call::Write, fd);
		if (step.kind == Kind::UnalignedShort) {
			const auto sector = step.bytes;
			const auto offset = posix::lseek(fd, 0, posix::kSEEK_CUR);
			const int flags = posix::fcntl(fd, posix::kF_GETFL);
			// Refuse to simulate this on buffered, unaligned or non-seekable I/O.
			if (flags < 0 || !(flags & posix::kO_DIRECT) || sector < 2 || n < sector ||
				n % sector || reinterpret_cast<std::uintptr_t>(buf) % sector ||
				offset < 0 || static_cast<std::uintmax_t>(offset) % sector) {
				posix::error() = posix::kEINVAL;
				return -1;
			}
			const auto written = __real_write(fd, buf, sector);
			if (written != static_cast<posix::ssize_t>(sector)) {
				return written;
			}
			if (posix::lseek(fd, -1, posix::kSEEK_CUR) != offset + written - 1) { posix::error() = posix::kEIO; return -1; }
			recordEffect(Call::Write);
			return written - 1;
		}
		return transferStep(step, n, [&](std::size_t count) { return __real_write(fd, buf, count); });
	}

	/**
	 * @brief Intercept pwrite to apply the fixture’s scripted behavior.
	 */
	posix::ssize_t __wrap_pwrite(int fd, const void* buf, std::size_t n, posix::off_t off) {
		const auto step = next(Call::Pwrite, fd);
		if (step.kind == Kind::UnalignedShort) {
			const auto sector = step.bytes;
			const int flags = posix::fcntl(fd, posix::kF_GETFL);
			if (flags < 0 || !(flags & posix::kO_DIRECT) || sector < 2 || n < sector ||
				n % sector || reinterpret_cast<std::uintptr_t>(buf) % sector ||
				off < 0 || static_cast<std::uintmax_t>(off) % sector) {
				posix::error() = posix::kEINVAL;
				return -1;
			}
			const auto written = __real_pwrite(fd, buf, sector, off);
			if (written != static_cast<posix::ssize_t>(sector)) {
				return written;
			}
			recordEffect(Call::Pwrite);
			return written - 1;
		}
		return transferStep(step, n, [&](std::size_t count) { return __real_pwrite(fd, buf, count, off); });
	}

	/**
	 * @brief Intercept fsync to apply the fixture’s scripted behavior.
	 */
	int __wrap_fsync(int fd) {
		const auto step = next(Call::Fsync, fd);
		if (step.kind == Kind::Error) { posix::error() = step.error; return -1; }
		return __real_fsync(fd);
	}

	/**
	 * @brief Intercept sync_file_range to apply the fixture’s scripted behavior.
	 */
	int __wrap_sync_file_range(int fd, posix::off_t off, posix::off_t len, unsigned int flags) {
		const auto step = next(Call::SyncRange, fd);
		if (step.kind == Kind::Error) { posix::error() = step.error; return -1; }
		return __real_sync_file_range(fd, off, len, flags);
	}

	/**
	 * @brief Intercept posix_fallocate to apply the fixture’s scripted behavior.
	 */
	int __wrap_posix_fallocate(int fd, posix::off_t off, posix::off_t len) {
		const auto step = next(Call::Fallocate, fd);
		// Unlike write/fsync, posix_fallocate returns the error number itself.
		if (step.kind == Kind::Error) {
			return step.error;
		}
		return __real_posix_fallocate(fd, off, len);
	}

	/**
	 * @brief Intercept ftruncate to apply the fixture’s scripted behavior.
	 */
	int __wrap_ftruncate(int fd, posix::off_t len) {
		const auto step = next(Call::Truncate, fd);
		if (step.kind == Kind::Error) { posix::error() = step.error; return -1; }
		return __real_ftruncate(fd, len);
	}

	/**
	 * @brief Intercept close to apply the fixture’s scripted behavior.
	 */
	int __wrap_close(int fd) {
		const auto step = next(Call::Close, fd);
		// Linux releases the descriptor even when close reports EIO/EINTR.
		// Always close the actual fixture fd; never simulate a leaked descriptor.
		const int result = __real_close(fd);
		if (result == 0 && step.kind == Kind::Error) {
			recordEffect(Call::Close);
			posix::error() = step.error;
			return -1;
		}
		return result;
	}
}
