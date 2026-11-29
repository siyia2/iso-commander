// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file
 * @brief Provides release-active assertions, temporary fixtures and test-group execution.
 */

#pragma once

import std;
import isocmd.platform.posix;

namespace isocmd_tests {

	namespace fs = std::filesystem;
	using Indices = std::vector<std::size_t>;

	// Unlike assert(), this remains active in release builds.
#define CHECK(...) do { if (!(__VA_ARGS__)) throw std::runtime_error( \
    std::string(__FILE__) + ":" + std::to_string(__LINE__) + ": " #__VA_ARGS__); } while (false)

	/**
	 * @brief Owns a temporary directory and removes its contents on scope exit.
	 */
	struct TempDir {
		fs::path path;

		TempDir() {

			auto pattern = (fs::temp_directory_path() / "isocmd-unit-XXXXXX").string();
			const char* p = posix::mkdtemp(pattern.data());
			if (!p) throw std::runtime_error("mkdtemp failed");
			path = p;

		}

		~TempDir() {

			std::error_code ec; fs::remove_all(path, ec);

		}

		TempDir(const TempDir&) = delete;
		TempDir& operator=(const TempDir&) = delete;
	};

	/**
	 * @brief Owns a read-only fixture descriptor.
	 */
	struct ReadFd {
		int fd;

		explicit ReadFd(const fs::path& p) : fd(posix::open(p.c_str(), posix::kO_RDONLY | posix::kO_CLOEXEC)) {

			CHECK(fd >= 0);

		}

		~ReadFd() {

			posix::close(fd);

		}

		ReadFd(const ReadFd&) = delete;
		ReadFd& operator=(const ReadFd&) = delete;
	};

	using Test = std::pair<const char*, void(*)()>;

	/**
	 * @brief Runs every registered test group, reports failures and returns a nonzero status on failure.
	 */
	inline int runTests(std::string_view suite, std::initializer_list<Test> tests) {

		int failures = 0;
		for (const auto& [name, test] : tests) {
			try { test(); std::cout << "PASS: " << name << std::endl; }
			catch (const std::exception& e) { ++failures; std::cerr << "FAIL: " << name << ": " << e.what() << '\n'; }
			catch (...) { ++failures; std::cerr << "FAIL: " << name << ": unknown exception\n"; }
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
