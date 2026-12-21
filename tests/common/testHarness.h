// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file testHarness.h
 * @brief Provides release-active assertions, temporary fixtures and test-group execution.
 */

#pragma once

import std;
import isocmd.platform.posix;

namespace isocmd_tests {

	namespace fs = std::filesystem;
	using Indices = std::vector<std::size_t>;

	// PTY drivers can print the captured screen and reap the child before exit.
	inline thread_local void (*onFailure)() = nullptr;

	[[noreturn]] inline void testFailure(std::string_view message) {
		std::cerr << "FAIL: " << message << std::endl;
		if (onFailure) onFailure();
		std::_Exit(1);
	}

	// Unlike assert(), this remains active in release builds.
#define CHECK(...) do { if (!(__VA_ARGS__)) ::isocmd_tests::testFailure( \
	std::string(__FILE__) + ":" + std::to_string(__LINE__) + ": " #__VA_ARGS__); } while (false)

	/**
	 * @brief Owns a temporary directory and removes its contents on scope exit.
	 */
	struct TempDir {
		fs::path path;

		/**
		 * @brief Create an isolated directory for test files.
		 */
		TempDir() {

			auto pattern = (fs::temp_directory_path() / "isocmd-unit-XXXXXX").string();
			const char* p = posix::mkdtemp(pattern.data());
			if (!p) ::isocmd_tests::testFailure("mkdtemp failed");
			path = p;

		}

		/**
		 * @brief Remove the temporary test directory and its contents.
		 */
		~TempDir() {

			std::error_code ec; fs::remove_all(path, ec);

		}

		/**
		 * @brief Disallow copy construction of this TempDir instance.
		 */
		TempDir(const TempDir&) = delete;

		/**
		 * @brief Disallow copy assignment of this TempDir instance.
		 */
		TempDir& operator=(const TempDir&) = delete;
	};

	/**
	 * @brief Owns a read-only fixture descriptor.
	 */
	struct ReadFd {
		int fd;

		/**
		 * @brief Open a fixture file for reading.
		 */
		explicit ReadFd(const fs::path& p) : fd(posix::open(p.c_str(), posix::kO_RDONLY | posix::kO_CLOEXEC)) {

			CHECK(fd >= 0);

		}

		/**
		 * @brief Close the fixture's read descriptor.
		 */
		~ReadFd() {

			posix::close(fd);

		}

		/**
		 * @brief Disallow copy construction of this ReadFd instance.
		 */
		ReadFd(const ReadFd&) = delete;

		/**
		 * @brief Disallow copy assignment of this ReadFd instance.
		 */
		ReadFd& operator=(const ReadFd&) = delete;
	};

	/** @brief List reserved copy partials, including non-regular directory entries. */
	inline std::vector<fs::path> copyPartials(const fs::path& directory) {

		std::vector<fs::path> result;
		for (const auto& entry : fs::directory_iterator(directory)) {
			const auto name = entry.path().filename().string();
			if (name.starts_with(".isocmd-copy-v3-") && name.ends_with(".part"))
				result.push_back(entry.path());
		}
		return result;

	}

	using Test = std::pair<const char*, void(*)()>;

	/**
	 * @brief Runs every registered test group, reports failures and returns a nonzero status on
	 * failure.
	 */
	inline int runTests(std::string_view suite, std::initializer_list<Test> tests) {

		int failures = 0;
		for (const auto& [name, test] : tests) {
			// Start each group before it creates any worker threads. A failed
			// assertion in any thread fails only that group.
			std::cout.flush();
			const auto child = posix::fork();
			if (child == 0) {
				test();
				return 0;
			}
			int status = 0;
			posix::pid_t result = -1;
			if (child > 0) {
				do { result = posix::waitpid(child, &status, 0); }
				while (result < 0 && posix::error() == posix::kEINTR);
			}
			if (result > 0 && posix::exited(status) && posix::exitStatus(status) == 0)
				std::cout << "PASS: " << name << std::endl;
			else {
				++failures;
				std::cerr << "FAIL: " << name << std::endl;
			}
		}
		std::cout << tests.size() - failures << '/' << tests.size() << ' ' << suite << " groups passed\n";
		return failures ? 1 : 0;

	}

	/**
	 * @brief Writes fixture bytes to a binary file and checks the final stream state.
	 */
	inline void writeFile(const fs::path& path, std::string_view data) {

		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		out.write(data.data(), static_cast<std::streamsize>(data.size()));
		out.close(); CHECK(out.good());

	}

	/**
	 * @brief Reads a binary fixture into a string.
	 */
	inline std::string readFile(const fs::path& path) {

		std::ifstream in(path, std::ios::binary);
		CHECK(in.good());
		return {std::istreambuf_iterator<char>(in), {}};

	}
} // namespace isocmd_tests
