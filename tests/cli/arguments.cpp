// SPDX-License-Identifier: GPL-3.0-or-later
#include "runner.h"

namespace isocmd_tests::cli {
	static void testPermissions(Runner& cli);

	void testArguments(Runner& cli) {
		const auto& r = cli.result;
		for (const std::string flag : {"--version", "-v"}) {
			cli.run("CLI version " + flag, 0, {flag});
			CHECK(ExpectedText("Iso Commander v").presentIn(r.out));
			CHECK(ExpectedText("").matches(r.rawErr));
		}

		const auto reject = [&](const std::string& message, Args arguments,
			std::source_location where = std::source_location::current()) {
			std::string name = "CLI parser";
			for (const auto& arg : arguments) { name += " " + arg; }
			cli.run(name, 1, std::move(arguments), where);
			CHECK(ExpectedText("Error:").presentIn(r.err));
			CHECK(ExpectedText(message, where).presentIn(r.err));
			CHECK(ExpectedText("Warning:").absentFrom(r.err));
			CHECK(ExpectedText("").matches(r.rawOut));
		};
		reject("Unknown action: 'not-an-action'.", {"not-an-action"});
		reject("Unknown action: 'not-an-action'.", {"not-an-action", "dummy"});
		reject("Unknown option '--invalid'.", {"--invalid"});
		reject("Option '--silent' must follow the action keyword.", {"--silent"});
		for (const std::string action : {"import", "mount", "umount", "unmount", "c2iso", "w2usb"}) {
			for (const std::string flag : {"--invalid", "-x", "--"}) {
				reject("Unknown option '" + flag + "'.", {action, flag});
				reject("Unknown option '" + flag + "'.", {action, "--silent", flag, "dummy"});
				reject("Unknown option '" + flag + "'.", {action, "dummy", flag});
			}
		}
		for (const std::string action : {"import", "mount", "c2iso"}) {
			reject("Invalid depth option: '-dinvalid'.", {action, "-d-1", "-dinvalid", "--silent"});
			reject("Unknown option '--invalid'.", {action, "-d-1", "--invalid", "--silent"});
		}
		reject("Option '--silent' must follow the action keyword.", {"--silent", "mount"});
		reject("Invalid depth option: '-dinvalid'.", {"mount", "-dinvalid", "dummy"});
		reject("Invalid depth option: '-d9999999999999999999'.", {"c2iso", "-d9999999999999999999", "dummy"});
		reject("Invalid depth option: '-d'.", {"c2iso", "-d", "dummy"});
		reject("Invalid depth option: '-d1x'.", {"c2iso", "--silent", "-d1x", "dummy"});
		reject("Option '--silent' must precede all paths.", {"mount", "dummy", "--silent"});
		reject("Option '-d0' must precede all paths.", {"c2iso", "dummy", "-d0"});
		reject("ISO paths must precede device paths", {"w2usb", "/dev/isocmd-test-does-not-exist", "dummy.iso"});
		reject("Option '--silent' must precede all paths.", {"w2usb", "dummy.iso", "--silent"});
		reject("Option '--verify' must precede all paths.", {"w2usb", "dummy.iso", "--verify"});
		for (const std::string action : {"import", "mount", "umount", "unmount", "c2iso"}) {
			reject("Option '--verify' is only supported by w2usb.", {action, "--verify", "dummy"});
			reject("Option '--verify' is only supported by w2usb.", {action, "--silent", "--verify", "dummy"});
		}
		reject("Unknown option '--ccd'.", {"--ccd", "c2iso"});
		reject("Unknown option '--ccd'.", {"c2iso", "--ccd", "dummy"});
		reject("Unknown option '--ccd'.", {"c2iso", "dummy", "--ccd"});
		for (const std::string flag : {"--bin", "--img", "--mdf", "--nrg", "--daa", "--gbi", "--uif", "--b5i", "--bwi", "--cdi", "--pdi"}) {
			reject("Option '" + flag + "' must follow the action keyword.", {flag, "c2iso"});
			reject("Option '" + flag + "' must precede all paths.", {"c2iso", "dummy", flag});
			for (const std::string action : {"import", "mount", "umount", "unmount", "w2usb"}) {
				reject("Option '" + flag + "' is only supported by c2iso.", {action, "--silent", flag, "dummy"});
			}
		}
		for (const std::string action : {"w2usb", "umount", "unmount"}) {
			for (const std::string depth : {"-d1", "-d0", "-d-1", "-dinvalid", "-d"}) {
				reject("Option '" + depth + "' is only supported by mount, import and c2iso.", {action, depth, "dummy"});
				reject("Option '" + depth + "' is only supported by mount, import and c2iso.", {action, "--silent", depth, "dummy"});
			}
		}
		for (const std::string action : {"umount", "unmount"}) {
			reject("'all' must be used as the sole unmount argument.", {action, "all", "asd"});
			reject("'all' must be used as the sole unmount argument.", {action, "asd", "all"});
			reject("'all' must be used as the sole unmount argument.", {action, "all", "all"});
			reject("'all' must be used as the sole unmount argument.", {action, "--silent", "first", "all", "last"});
		}
		// Large explicit argument lists must be rejected normally, not terminate by signal.
		for (const std::string action : {"import", "c2iso"}) {
			for (const int count : {400, 500, 1000, 5000}) {
				Args input{action, "--silent"};
				for (int i = 0; i < count; ++i) {
					input.push_back(absoluteName("missing-large-batch-" + std::to_string(i) + ".bin"));
				}
				cli.run(action + " large missing operand batch", 1, input);
				CHECK(r.expectQuiet());
				input.push_back("--invalid");
				cli.run(action + " large batch with invalid trailing option", 1, input);
				CHECK(ExpectedText("Unknown option '--invalid'.").presentIn(r.err));
				CHECK(ExpectedText("").matches(r.rawOut));
			}
		}
		testPermissions(cli);
	}

	static void testPermissions(Runner& cli) {
		const auto& r = cli.result;
		if (posix::geteuid() == 0) { return; }
		cli.run("reject direct interactive helper invocation", 1, {"--isocmd-tui-batch-v1", "mount"});
		CHECK(ExpectedText("Invalid or unauthorized interactive batch.").presentIn(r.err));
		CHECK(ExpectedText("").matches(r.rawOut));
		fs::create_directory("empty");
		writeFile("expected.iso", "permission fixture");
		for (bool silent : {false, true}) {
			for (const std::string action : {"mount", "unmount", "umount", "w2usb"}) {
				Args input{action};
				if (silent) { input.push_back("--silent"); }
				const bool usb = action == "w2usb";
				input.push_back(absoluteName(usb ? "expected.iso" : "empty"));
				if (usb) { input.push_back("/dev/isocmd-test-does-not-exist"); }
				cli.run(action + " permission rejection", 1, input);
				const auto operation = usb ? "writing ISOs to USB devices" :
					(action == "mount" ? "mounting ISOs" : "unmounting ISOs");
				CHECK(ExpectedText("Error: Root privileges required for "s + operation + ".").presentIn(r.err));
				CHECK(ExpectedText("Validation errors:").absentFrom(r.err));
				CHECK(ExpectedText("").matches(r.rawOut));
			}
		}
	}
} // namespace isocmd_tests::cli
