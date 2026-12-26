// SPDX-License-Identifier: GPL-3.0-or-later
#include "runner.h"

namespace isocmd_tests::cli {
	/** @brief Return the length of a complete CSI sequence, preserving incomplete escapes. */
	static std::size_t csiLength(std::string_view input) {
		if (!input.starts_with("\x1b[")) { return 0; }
		std::size_t i = 2;
		while (i < input.size() && input[i] >= '0' && input[i] <= '?') { ++i; }
		while (i < input.size() && input[i] >= ' ' && input[i] <= '/') { ++i; }
		return i < input.size() && input[i] >= '@' && input[i] <= '~' ? i + 1 : 0;
	}

	/** @brief Strip CSI and editor delimiters, keeping newlines significant. */
	static std::string normalizeStream(std::string_view raw) {
		std::string text;
		text.reserve(raw.size());
		while (!raw.empty()) {
			if (raw.front() == '\x1b') {
				if (const auto length = csiLength(raw)) {
					raw.remove_prefix(length);
					continue;
				}
			}
			const char c = raw.front();
			if (c != '\1' && c != '\2') { text += c == '\r' ? '\n' : c; }
			raw.remove_prefix(1);
		}
		return text;
	}

	void Result::normalize() {
		out = normalizeStream(rawOut);
		err = normalizeStream(rawErr);
	}

	Result Runner::capture(const Args& args) const {
		TempDir temp;
		const auto out = temp.path / "stdout", err = temp.path / "stderr";
		Args command{"timeout", "-k", "2s", "30s", app};
		command.insert(command.end(), args.begin(), args.end());
		std::vector<char*> argv;
		for (auto& arg : command) {
			argv.push_back(arg.data());
		}
		argv.push_back(nullptr);

		posix::posix_spawn_file_actions_t actions;
		CHECK(posix::posix_spawn_file_actions_init(&actions) == 0);
		struct Cleanup {
			posix::posix_spawn_file_actions_t& actions;
			~Cleanup() { posix::posix_spawn_file_actions_destroy(&actions); }
		} cleanup{actions};
		CHECK(posix::posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", posix::kO_RDONLY, 0) == 0);
		CHECK(posix::posix_spawn_file_actions_addopen(&actions, 1, out.c_str(), posix::kO_WRONLY | posix::kO_CREAT, 0600) == 0);
		CHECK(posix::posix_spawn_file_actions_addopen(&actions, 2, err.c_str(), posix::kO_WRONLY | posix::kO_CREAT, 0600) == 0);
		posix::pid_t child;
		CHECK(posix::posix_spawnp(&child, argv.front(), &actions, nullptr, argv.data(), posix::environment()) == 0);
		int status;
		posix::pid_t waited;
		do {
			waited = posix::waitpid(child, &status, 0);
		} while (waited == -1 && posix::error() == posix::kEINTR);
		CHECK(waited == child);
		Result r;
		r.status = posix::exited(status) ? posix::exitStatus(status) : -1;
		r.rawOut = readFile(out);
		r.rawErr = readFile(err);
		r.normalize();
		return r;
	}

	void Runner::verify(int expected, std::source_location where) {
		const auto& err = result.rawErr;
		if (result.status != expected || err.contains("AddressSanitizer") || err.contains("LeakSanitizer") ||
			err.contains("ThreadSanitizer") || err.contains("UndefinedBehaviorSanitizer") || err.contains("runtime error:")) {
			throw std::runtime_error(std::format("{}:{}: exit {} (expected {}), check stderr for sanitizer errors",
				where.file_name(), where.line(), result.status, expected));
		}
		++passed;
	}

	void Runner::begin(std::string name, std::string_view action, std::source_location where) {
		invocation = where;
		label = std::move(name);
		implementation = "automation.cpp";
		if (!label.starts_with("CLI parser")) {
			if (action == "c2iso") { implementation = "ops/convert.cpp"; }
			if (action == "import") { implementation = "ops/import.cpp"; }
			if (action == "mount") { implementation = "ops/mount.cpp"; }
			if (action == "unmount" || action == "umount") { implementation = "ops/umount.cpp"; }
			if (action == "w2usb") { implementation = "ops/write.cpp"; }
		}
		result = {};
	}

	void Runner::run(std::string name, int expected, Args args, std::source_location where) {
		begin(std::move(name), args.empty() ? "" : args.front(), where);
		result = capture(args);
		verify(expected, where);
	}

	std::string Runner::report(std::string_view reason) const {
		if (label.empty()) { return failureReport("CLI test runner", reason); }
		auto message = failureReport(label, reason, "src/frontend/cli/" + implementation, invocation);
		message += "\n--- stdout ---\n";
		message += result.rawOut;
		if (!message.ends_with('\n')) { message += '\n'; }
		message += "--- stderr ---\n";
		message += result.rawErr;
		if (!message.ends_with('\n')) { message += '\n'; }
		return message;
	}
} // namespace isocmd_tests::cli

int main(int argc, char** argv) {
	using namespace isocmd_tests::cli;
	Runner cli;
	try {
		CHECK(argc == 3 || argc == 5);
		const std::string_view mode = argv[2];
		CHECK((mode == "write") == (argc == 5));
		const auto sandbox = std::getenv("ISOCMD_TEST_SANDBOX");
		CHECK(sandbox && std::filesystem::current_path() == sandbox);
		const auto home = std::getenv("HOME");
		CHECK(home && std::filesystem::path(sandbox) / "home" == home);
		cli.app = argv[1];
		if (mode == "unit") {
			testDiagnostics();
			testArguments(cli);
			testImports(cli);
		} else if (mode == "converters") {
			testConversion(cli);
			testRegistration(cli);
		} else if (mode == "diagnostics") {
			testDiagnostics();
			return 0;
		} else if (mode == "write") {
			checkWrite(cli, argv[3], std::stoi(argv[4]));
			return 0; // The shell reports the total across all Write2USB scenarios.
		} else {
			testPrivileged(cli, mode);
		}
		std::cout << "PASS: " << cli.passed << " CLI invocations\n";
	} catch (const std::exception& e) {
		std::cerr << cli.report(e.what());
		return 1;
	}
}
