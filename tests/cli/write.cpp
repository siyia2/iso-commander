// SPDX-License-Identifier: GPL-3.0-or-later
#include "runner.h"

namespace isocmd_tests::cli {
	/** @brief Compare a read-only descriptor supplied by the isolated runner through EOF. */
	static void compareDevice(int fd, std::string_view fixture) {
		std::ifstream expected(std::string(fixture) + ".expected", std::ios::binary);
		CHECK(expected.good());
		std::array<char, 65536> bytes, reference;
		std::size_t offset = 0;
		while (true) {
			const auto n = posix::read(fd, bytes.data(), bytes.size());
			if (n < 0 && posix::error() == posix::kEINTR) { continue; }
			CHECK(n >= 0);
			if (n == 0) { break; }
			expected.read(reference.data(), n);
			CHECK_EQ(expected.gcount(), n);
			const auto diff = std::mismatch(bytes.begin(), bytes.begin() + n, reference.begin());
			if (diff.first != bytes.begin() + n) {
				throw std::runtime_error(std::format("{}:{}: target {} differs from {} at byte {}",
					__FILE__, __LINE__, fd == 3 ? "A" : "B", fixture, offset + (diff.first - bytes.begin())));
			}
			offset += n;
		}
		CHECK_EQ(offset, 16 * 1024 * 1024);
		CHECK(expected.peek() == std::char_traits<char>::eof() && !expected.bad());
	}

	struct WriteCase {
		std::string_view name, first, second, status, counts;
	};

	static constexpr WriteCase writes[] = {
		{"invalid-image", "zero", "zero", "FAILED", "0/1"},
		{"single", "a", "zero", "COMPLETED", "1/1"},
		{"broadcast", "a", "a", "COMPLETED", "2/2"},
		{"paired", "b", "a", "COMPLETED", "2/2"},
		{"partial", "a", "zero", "PARTIAL", "1/2"},
		{"padded", "padded", "zero", "COMPLETED", "1/1"}
	};

	static void checkRejection(const Result& r, std::string_view name) {
		CHECK(ExpectedText("").matches(r.rawOut) && ExpectedText("Validation errors:").presentIn(r.err));
		if (name == "capacity") {
			CHECK(ExpectedText("ISO exceeds target device capacity:").presentIn(r.err));
			CHECK(ExpectedText("oversized.iso").presentIn(r.err) && ExpectedText("/dev/sdzzy").presentIn(r.err));
		} else if (name == "duplicate") {
			CHECK(ExpectedText("'/dev/sdzzy' is listed more than once").presentIn(r.err));
		} else if (name == "mounted") {
			CHECK(ExpectedText("'/dev/sdzzy' or its partitions are mounted").presentIn(r.err));
		} else {
			CHECK(name == "busy");
			CHECK(ExpectedText("'/dev/sdzzy' has pending kernel-level tasks").presentIn(r.err));
		}
		compareDevice(3, "zero");
		compareDevice(4, "zero");
	}

	/** @brief Match a complete progress status before a space, newline or end of output. */
	static bool hasStatus(std::string_view out, std::string_view token) {
		for (auto pos = out.find(token); pos != out.npos; pos = out.find(token, pos + 1)) {
			const auto end = pos + token.size();
			if (end == out.size() || out[end] == ' ' || out[end] == '\n') { return true; }
		}
		return false;
	}

	/** @brief The standalone CLI runner checks the host independently of the writer. */
	static bool supportsVerification() {
		return __builtin_cpu_supports("pclmul") && __builtin_cpu_supports("ssse3");
	}

	/** @brief Keep the denominator even when the CPU cannot verify any device. */
	static std::string verifiedCounts(std::string_view written) {
		return supportsVerification() ? std::string(written) : "0" + std::string(written.substr(written.find('/')));
	}

	/** @brief Expected terminal status for a successful device. */
	static std::string_view successStatus(bool verify) {
		return !verify ? "DONE" : supportsVerification() ? "PASS" : "N/A";
	}

	static void checkProgress(const Result& r, const WriteCase& item, bool verify) {
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK(ExpectedText(std::format("Status: write2usb → {}", item.status)).presentIn(r.out));
		const auto counts = std::format("Written: {} | ", item.counts);
		if (verify) {
			CHECK(ExpectedText(counts + std::format("Verified: {} | Time Elapsed:", verifiedCounts(item.counts))).presentIn(r.out));
		} else {
			CHECK(ExpectedText(counts + "Time Elapsed:").presentIn(r.out));
			CHECK(ExpectedText("Verified:").absentFrom(r.out));
		}
		const auto success = successStatus(verify);
		CHECK(!hasStatus(r.out, verify ? "] DONE" : "] PASS"));
		if (item.first == "zero") {
			CHECK(hasRecord(r.out, "bad-write.iso", "/dev/sdzzy", "FAIL"));
		} else {
			CHECK(hasRecord(r.out, std::string(item.first) + ".iso", "/dev/sdzzy", success));
		}
		if (item.name == "partial") {
			CHECK(hasRecord(r.out, "bad-write.iso", "/dev/sdzzz", "FAIL"));
		} else if (item.second != "zero") {
			CHECK(hasRecord(r.out, "a.iso", "/dev/sdzzz", success));
		}
	}

	/** @brief Check Windows write summary and verification counts. */
	static void checkWindowsSummary(const Result& r, bool mixed, bool tooSmall, bool verify) {
		const std::string_view status = mixed ? "PARTIAL" : (tooSmall ? "FAILED" : "COMPLETED");
		const std::string counts = mixed ? "1/2" : (tooSmall ? "0/1" : "1/1");
		CHECK(ExpectedText("").matches(r.rawErr));
		CHECK(ExpectedText(std::format("Status: write2usb → {}", status)).presentIn(r.out));
		if (verify) {
			CHECK(ExpectedText(std::format("Written: {} | Verified: {} | Time Elapsed:", counts, verifiedCounts(counts))).presentIn(r.out));
		} else {
			CHECK(ExpectedText(std::format("Written: {} | Time Elapsed:", counts)).presentIn(r.out));
			CHECK(ExpectedText("Verified:").absentFrom(r.out));
		}
	}

	/** @brief Check Windows per-device result records. */
	static void checkWindowsRecords(const Result& r, std::string_view scenario, bool mixed, bool tooSmall, bool verify) {
		// A FAT-only layout is exercised by the mixed case; too-small needs the full layout.
		const std::string image = std::string("windows-") +
			(mixed ? "fat-only" : (tooSmall ? "full" : std::string(scenario))) + ".iso";
		CHECK(hasRecord(r.out, image, "/dev/sdzzy", tooSmall ? "FAIL" : successStatus(verify)));
		if (mixed) {
			CHECK(hasRecord(r.out, "bad-write.iso", "/dev/sdzzz", "FAIL"));
		}
	}

	/**
	 * @brief Check a Windows media write: windows-[verify-]LAYOUT-{silent,verbose}.
	 * The shell has already compared the files on the target partitions.
	 */
	static void checkWindowsWrite(Runner& cli, std::string_view scenario) {
		auto& r = cli.result;
		const bool verify = scenario.starts_with("verify-");
		if (verify) { scenario.remove_prefix(7); }
		const bool verbose = scenario.ends_with("-verbose");
		CHECK(verbose || scenario.ends_with("-silent"));
		scenario.remove_suffix(verbose ? 8 : 7);
		if (scenario == "oversized") {
			CHECK(ExpectedText("").matches(r.rawOut));
			CHECK(ExpectedText("ISO exceeds target device capacity:").presentIn(r.err));
			CHECK(ExpectedText("windows-oversized.iso").presentIn(r.err));
			CHECK(ExpectedText("/dev/sdzzy").presentIn(r.err));
			cli.verify(1, std::source_location::current());
			return;
		}
		CHECK(scenario == "fat-only" || scenario == "full" || scenario == "mixed" || scenario == "too-small");
		const bool mixed = scenario == "mixed", tooSmall = scenario == "too-small";
		if (verbose) {
			checkWindowsSummary(r, mixed, tooSmall, verify);
			checkWindowsRecords(r, scenario, mixed, tooSmall, verify);
		} else {
			CHECK(r.expectQuiet());
		}
		if (mixed) {
			compareDevice(4, "zero");
		}
		cli.verify(mixed || tooSmall ? 1 : 0, std::source_location::current());
	}

	/** @brief Inspect a completed shell invocation without opening a device by name. */
	void checkWrite(Runner& cli, std::string_view scenario, int status) {
		cli.begin("w2usb: " + std::string(scenario), "w2usb", std::source_location::current());
		auto& r = cli.result;
		r.status = status;
		r.rawOut = readFile("cli.stdout.raw");
		r.rawErr = readFile("cli.stderr.raw");
		r.normalize();
		if (scenario.starts_with("windows-")) {
			checkWindowsWrite(cli, scenario.substr(8));
			return;
		}
		if (scenario == "capacity" || scenario == "duplicate" || scenario == "mounted" || scenario == "busy") {
			checkRejection(r, scenario);
			cli.verify(1, std::source_location::current());
			return;
		}
		const bool verify = scenario.starts_with("verify-");
		if (verify) { scenario.remove_prefix(7); }
		const bool verbose = scenario.ends_with("-verbose");
		CHECK(verbose || scenario.ends_with("-silent"));
		scenario.remove_suffix(verbose ? 8 : 7);
		const auto item = std::ranges::find(writes, scenario, &WriteCase::name);
		CHECK(item != std::end(writes));
		CHECK(item->name != "padded" || verify);
		if (verbose) {
			checkProgress(r, *item, verify);
		} else {
			CHECK(r.expectQuiet());
		}
		compareDevice(3, item->first);
		compareDevice(4, item->second);
		cli.verify(item->status == "COMPLETED" ? 0 : 1, std::source_location::current());
	}
} // namespace isocmd_tests::cli
