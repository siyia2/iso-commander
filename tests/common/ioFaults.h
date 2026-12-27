// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file ioFaults.h
 * @brief Defines inode-specific fault plans and their scoped activation.
 */

#pragma once

/**
 * Share the test harness and its standard-library and POSIX imports.
 */
#include "testHarness.h"

/**
 * A rule matches one explicitly registered file/device identity,
 * never an arbitrary descriptor or a path prefix.
 */
namespace isocmd_tests::io_faults {
	enum class Call { Read, Write, Pwrite, Fsync, SyncRange, Fallocate, Truncate, Close, Count };
	enum class Kind { Pass, Error, Zero, Short, CancelAfterShort, UnalignedShort, CorruptRead };
	struct Step {
		Kind kind = Kind::Pass;
		int error = 0;
		std::size_t bytes = 0;
		void (*cancel)() = nullptr;
		void (*before)() = nullptr;
	};

	/**
	 * @brief Create a failing syscall step with the requested error number.
	 */
	inline Step error(int code) {
		return {Kind::Error, code};
	}

	/**
	 * @brief Simulate a transfer that makes no progress.
	 */
	inline Step zero() {
		return {Kind::Zero};
	}

	/**
	 * @brief Arrange to alter the data returned by a read.
	 */
	inline Step corruptRead() {
		return {Kind::CorruptRead};
	}

	/**
	 * @brief Limit the next transfer to the requested byte count.
	 */
	inline Step shortTransfer(std::size_t n) {
		return {Kind::Short, 0, n};
	}

	/**
	 * Emulate a kernel reporting an unaligned count from an aligned O_DIRECT
	 * request. Commit one complete sector, then rewind its final byte so the
	 * reported count and descriptor offset agree. The last byte may already have
	 * reached storage; a successful restart must overwrite it correctly.
	 */
	/**
	 * @brief Simulate a direct transfer ending off a sector boundary.
	 */
	inline Step unalignedDirectShort(std::size_t sector) {
		return {Kind::UnalignedShort, 0, sector};
	}

	/**
	 * @brief Request cancellation immediately after a partial transfer.
	 */
	inline Step cancelAfterShort(std::size_t n, void (*cancel)()) {
		return {Kind::CancelAfterShort, 0, n, cancel};
	}

	/**
	 * @brief Run the observation callback just before the intercepted operation.
	 */
	inline Step observeBefore(void (*observe)()) {
		Step step;
		step.before = observe;
		return step;
	}

	struct Identity {
		posix::Stat value{};

		/**
		 * @brief Capture the descriptor identity used to restrict fault injection.
		 */
		explicit Identity(int fd) {
			if (posix::fstat(fd, &value) != 0) {
				throw std::runtime_error("fault target fstat failed");
			}
			if (!posix::isRegular(value.st_mode) && !posix::isDirectory(value.st_mode) && !posix::isBlock(value.st_mode)) {
				throw std::runtime_error("fault target must be a regular file, directory or verified block device");
			}
		}

		/**
		 * @brief Compare a descriptor's filesystem identity with the fixture target.
		 */
		bool matches(int fd) const noexcept;
	};

	struct Rule {
		std::optional<Identity> target;
		/**
		 * Alternative to target for files whose names the production code chooses:
		 * match only writable regular files directly inside this directory.
		 */
		std::string directory;
		std::vector<Step> steps;
		std::atomic<std::size_t> calls{0};
		/**
		 * Actual descriptor flags seen by the positional-write wrapper.
		 */
		std::atomic<int> statusFlags{-1};
		/**
		 * Descriptor flags observed on the actual intercepted descriptor.
		 */
		std::atomic<int> descriptorFlags{-1};
		/**
		 * Count simulated results that require an actual successful syscall first.
		 */
		std::atomic<std::size_t> effects{0};

		/**
		 * @brief Install an ordered sequence of faults for a specific file.
		 */
		void set(const Identity& identity, std::initializer_list<Step> sequence) {
			target = identity;
			directory.clear();
			steps = sequence;
			calls = 0;
			statusFlags = -1;
			descriptorFlags = -1;
			effects = 0;
		}

		/**
		 * @brief Install faults for output files created inside a private fixture directory.
		 */
		void setOutputsIn(const std::filesystem::path& fixtureDirectory, std::initializer_list<Step> sequence) {
			target.reset();
			directory = std::filesystem::canonical(fixtureDirectory).string();
			steps = sequence;
			calls = 0;
			statusFlags = -1;
			descriptorFlags = -1;
			effects = 0;
		}

		/**
		 * @brief Report whether the planned fault steps have all run.
		 */
		bool consumed() const {
			return calls.load() >= steps.size();
		}
	};

	struct Plan {
		std::array<Rule, static_cast<std::size_t>(Call::Count)> rules;

		/**
		 * @brief Return the injection plan for a particular system call.
		 */
		Rule& operator[](Call op) {
			return rules[static_cast<std::size_t>(op)];
		}
	};

	/**
	 * Configure the plan before installing it. All writer threads must have joined
	 * before its scope ends. Counters are atomic; rules are immutable while active.
	 */
	class Scope {
	public:
		/**
		 * @brief Install the fault injection plan for the lifetime of this scope.
		 */
		explicit Scope(Plan& plan);

		/**
		 * @brief Restore the previous fault injection state.
		 */
		~Scope();

		/**
		 * @brief Disallow copy construction of this Scope instance.
		 */
		Scope(const Scope&) = delete;

		/**
		 * @brief Disallow copy assignment of this Scope instance.
		 */
		Scope& operator=(const Scope&) = delete;
	};
} // namespace isocmd_tests::io_faults
