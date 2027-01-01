// SPDX-License-Identifier: GPL-3.0-or-later
#include "runner.h"

namespace isocmd_tests::cli {
	static Args matchingLines(const std::string& text, std::string_view token) {
		std::istringstream input(text);
		Args lines;
		for (std::string line; std::getline(input, line);) {
			if (line.contains(token)) { lines.push_back(line); }
		}
		return lines;
	}

	/** @brief Use only invalid operands and a character device for host-side validation. */
	static void validation(Runner& cli, bool silent) {
		const auto& r = cli.result;
		const auto valid = absoluteName("valid-name.iso"), empty = absoluteName("empty.iso");
		const auto missing = absoluteName("missing.iso"), wrong = absoluteName("wrong.txt");
		const auto reject = [&](std::string name, Args args, std::source_location where = std::source_location::current()) {
			if (silent) { args.insert(args.begin(), "--silent"); }
			args.insert(args.begin(), "w2usb");
			cli.run("w2usb: " + name + (silent ? " (silent)" : ""), 1, args, where);
			CHECK(ExpectedText("").matches(r.rawOut));
			CHECK(ExpectedText("Validation errors:").presentIn(r.err));
			return matchingLines(r.err, " • ");
		};
		CHECK_EQ(reject("no ISO", {}), Args{" • No ISO files specified."});
		CHECK_EQ(reject("no target", {valid}), Args{" • No target devices specified."});
		CHECK(reject("count mismatch", {valid, empty, "/dev/null"}) ==
			Args{" • ISO count: 2, device count: 1; use one ISO for all devices or one device per ISO."});
		const auto device = " • '/dev/null' is not a removable USB block device."s;
		const auto duplicate = " • '/dev/null' is listed more than once."s;
		CHECK_EQ(reject("invalid target", {valid, "/dev/null"}), Args{device});
		const auto link = absoluteName("linked.iso");
		CHECK_EQ(reject("linked image", {link, "/dev/null"}), Args{" • '" + link + "' is not a regular file.", device});
		const auto broken = absoluteName("broken-source.iso");
		if (!fs::is_symlink(broken)) { fs::create_symlink("missing-source.iso", broken); }
		CHECK_EQ(reject("broken linked image", {broken, "/dev/null"}), Args{" • '" + broken + "' is not a regular file.", device});
		const auto absent = " • '" + missing + "' is not a regular file.";
		const auto invalid = " • '" + wrong + "' is not an ISO file.";
		const auto errors = reject("multiple errors", {missing, wrong, empty, "/dev/null", "/dev/null", "/dev/null"});
		CHECK(std::ranges::contains(errors, absent));
		CHECK(std::ranges::contains(errors, invalid));
		CHECK(std::ranges::contains(errors, " • '" + empty + "' is empty or unreadable."));
		CHECK(std::ranges::contains(errors, device));
		CHECK_EQ(std::ranges::count(errors, duplicate), 1);
		CHECK(reject("duplicate paths", {missing, wrong, missing, "/dev/null", "/dev/null", "/dev/null"}) ==
			Args{absent, invalid, device, duplicate});
	}

	static void mountInputs(Runner& cli) {
		const auto& r = cli.result;
		const auto missing = absoluteName("missing.iso"), wrong = absoluteName("wrong-mount.txt");
		const ExpectedText notice("\nNo ISO files to mount.\n\n");
		cli.run("mount: no paths", 0, {"mount"});
		CHECK(notice.matches(r.out) && ExpectedText("").matches(r.rawErr));
		cli.run("mount: surface scan", 0, {"mount", "-d0", absoluteName("empty-mount-input")});
		CHECK(ExpectedText("(surface scan)...").presentIn(r.out) && ExpectedText("No ISO files found to mount.").presentIn(r.out));
		CHECK(ExpectedText("").matches(r.rawErr));
		cli.run("mount: repeated invalid paths", 1, {"mount", missing, wrong, missing, wrong});
		const ExpectedText warnings("\nWarning: '" + missing + "' does not exist, skipping.\nWarning: '" +
			wrong + "' is not an ISO file, skipping.");
		CHECK(ExpectedText(warnings.text + "\n" + notice.text, warnings.defined).matches(r.err + r.out));
		CHECK(ExpectedText("No ISO files to mount.").presentIn(r.out));
		CHECK(warnings.presentIn(r.err));
		cli.run("mount: silent invalid paths", 1, {"mount", "--silent", missing, missing});
		CHECK(r.expectQuiet());
		fs::create_symlink("mount.iso", "mount-link.iso");
		cli.run("mount: reject file link", 1, {"mount", absoluteName("mount-link.iso")});
		CHECK(ExpectedText("is a symbolic link, skipping.").presentIn(r.err));
		CHECK(ExpectedText("No ISO files to mount.").presentIn(r.out));
		cli.run("mount: silent file link", 1, {"mount", "--silent", absoluteName("mount-link.iso")});
		CHECK(r.expectQuiet());
		cli.run("mount: invalid image", 1, {"mount", absoluteName("bad.iso")});
		CHECK(hasRecord(r.out, "✗ mount: ", "bad.iso", "{badFS}"));
		checkSummary(r.out, 0, 1, 0, "Mount");
		CHECK(!fs::exists("/mnt/ISOs"));
	}

	static fs::path mountBatch(Runner& cli) {
		const auto& r = cli.result;
		const auto iso = absoluteName("mount.iso"), bad = absoluteName("bad.iso");
		cli.run("mount: partial", 1, {"mount", iso, bad});
		CHECK(ExpectedText("Located 2 ISO files; Attempting to mount...").presentIn(r.out));
		CHECK(hasRecord(r.out, "✓ mount: ", "mount.iso", " → "));
		CHECK(hasRecord(r.out, "✓ mount: ", "mount.iso", "{iso9660}"));
		CHECK(hasRecord(r.out, "✗ mount: ", "bad.iso", "{badFS}"));
		checkSummary(r.out, 1, 1, 0, "Mount");
		auto it = fs::directory_iterator("/mnt/ISOs");
		CHECK(it != fs::directory_iterator{} && it->is_directory());
		const auto point = it->path();
		CHECK(++it == fs::directory_iterator{});
		CHECK_EQ(readFile(point / "marker.txt"), "isocmd mount test\n");
		cli.run("mount: existing", 0, {"mount", iso});
		CHECK(hasRecord(r.out, "– mount: ", "mount.iso", "{alrMounted}"));
		checkSummary(r.out, 0, 0, 1, "Mount");
		CHECK(ExpectedText("] 100% (0/1)").presentIn(r.out));
		cli.run("mount: skip and failure", 1, {"mount", iso, bad});
		checkSummary(r.out, 0, 1, 1, "Mount");
		CHECK(ExpectedText("] 100% (0/2)").presentIn(r.out));
		cli.run("umount: mixed all", 1, {"umount", "all", point.string()});
		CHECK_EQ(matchingLines(r.err, "Error:"), Args{"Error: 'all' must be used as the sole unmount argument."});
		CHECK(ExpectedText("").matches(r.rawOut) && readFile(point / "marker.txt") == "isocmd mount test\n");
		const auto outside = fs::path(absoluteName("empty-mount-input"));
		const auto outsideAlias = fs::path("/mnt/ISOs/outside-alias");
		fs::create_directory_symlink(outside, outsideAlias);
		for (const std::string action : {"umount", "unmount"}) {
			cli.run(action + ": reject outside alias", 1, {action, outsideAlias.string()});
			CHECK(ExpectedText("is not allowed.").presentIn(r.err));
			cli.run(action + ": silent outside alias", 1, {action, "--silent", outsideAlias.string()});
			CHECK(r.expectQuiet() && fs::is_symlink(outsideAlias) && fs::is_directory(outside));
			CHECK(readFile(point / "marker.txt") == "isocmd mount test\n");
		}
		CHECK(fs::remove(outsideAlias));
		const auto alias = absoluteName("mount-point-alias");
		fs::create_directory_symlink(point, alias);
		cli.run("umount: success through alias", 0, {"umount", alias});
		CHECK(fs::is_symlink(alias) && fs::remove(alias));
		CHECK(ExpectedText("Located 1 mount point; Attempting to unmount...").presentIn(r.out));
		CHECK(ExpectedText("✓ umount: " + point.string()).presentIn(r.out));
		checkSummary(r.out, 1, 0, 0, "Unmount");
		CHECK(!fs::exists(point) && !fs::exists("/mnt/ISOs"));
		return point;
	}

	static void invalidUnmounts(Runner& cli) {
		const auto& r = cli.result;
		const auto missing = absoluteName("missing-mount"), empty = absoluteName("empty-mount-input");
		for (const std::string action : {"umount", "unmount"}) {
			cli.run(action + ": invalid paths", 1, {action, missing, empty, missing, missing + "-2", empty});
			CHECK_EQ(matchingLines(r.err, "Warning: "), Args{
				"Warning: Use /mnt/ISOs/, all, or mount points under /mnt/ISOs/.",
				"Warning: '" + missing + "' does not exist or is not a valid mount point, skipping.",
				"Warning: '" + empty + "' is not allowed.",
				"Warning: '" + missing + "-2' does not exist or is not a valid mount point, skipping."});
			CHECK(ExpectedText("No ISO mount points found to unmount.").presentIn(r.out));
			cli.run(action + ": silent invalid paths", 1, {action, "--silent", empty, missing, missing});
			CHECK(r.expectQuiet());
		}
		cli.run("umount: empty scan", 0, {"umount", "all"});
		CHECK(ExpectedText("Scanning /mnt/ISOs for ISO mount points (surface scan)...").presentIn(r.out));
		CHECK(ExpectedText("No ISO mount points found to unmount.").presentIn(r.out) && ExpectedText("").matches(r.rawErr));
		const fs::path ordinary = "/mnt/ISOs/not-mounted";
		fs::create_directories(ordinary);
		writeFile(ordinary / "marker", "keep");
		cli.run("umount: ordinary directory", 1, {"umount", ordinary.string()});
		CHECK(hasRecord(r.out, "✗ umount: ", "not-mounted", "{notAnISO}"));
		checkSummary(r.out, 0, 1, 0, "Unmount");
		CHECK_EQ(readFile(ordinary / "marker"), "keep");
		CHECK(fs::remove(ordinary / "marker") && fs::remove(ordinary));
	}

	static void silentMounts(Runner& cli, const fs::path& point) {
		const auto& r = cli.result;
		const auto iso = absoluteName("mount.iso"), bad = absoluteName("bad.iso");
		writeFile("/mnt/ISOs/cleanup-marker", "keep");
		cli.run("mount: unrelated contents", 1, {"mount", "--silent", bad});
		CHECK(r.expectQuiet() && readFile("/mnt/ISOs/cleanup-marker") == "keep");
		CHECK(fs::remove("/mnt/ISOs/cleanup-marker"));
		cli.run("mount: silent failure", 1, {"mount", "--silent", bad});
		CHECK(r.expectQuiet() && !fs::exists("/mnt/ISOs"));
		cli.run("mount: silent success", 0, {"mount", "--silent", iso});
		CHECK(r.expectQuiet() && readFile(point / "marker.txt") == "isocmd mount test\n");
		cli.run("mount: silent skip", 0, {"mount", "--silent", iso});
		CHECK(r.expectQuiet());
		cli.run("unmount: silent all", 0, {"unmount", "--silent", "all"});
		CHECK(r.expectQuiet() && !fs::exists(point) && !fs::exists("/mnt/ISOs"));
		cli.run("umount: silent invalid", 1, {"umount", "--silent", absoluteName("missing-mount")});
		CHECK(r.expectQuiet());
		if (fs::is_directory("/mnt/ISOs")) { CHECK(fs::remove("/mnt/ISOs")); }
		cli.run("umount: absent directory", 0, {"umount", "all"});
		CHECK(ExpectedText("No ISO mount points found to unmount.").presentIn(r.out) && ExpectedText("").matches(r.rawErr));
		writeFile("/mnt/ISOs", "");
		cli.run("umount: scan failure", 1, {"umount", "all"});
		CHECK(ExpectedText("Warning: '/mnt/ISOs' Error scanning directory:").presentIn(r.err));
		CHECK(r.err.ends_with('.') || ExpectedText(".\n").presentIn(r.err));
		cli.run("unmount: silent scan failure", 1, {"unmount", "--silent", "all"});
		CHECK(r.expectQuiet());
		CHECK(fs::remove("/mnt/ISOs"));
		cli.run("mount: negative depth", 0, {"mount", "-d-1", "--silent", absoluteName("empty-mount-input")});
		CHECK(r.expectQuiet());
	}

	static void checkMountIsolation() {
		CHECK(!fs::equivalent("/proc/self/ns/mnt", "/proc/1/ns/mnt"));
		CHECK(!fs::is_symlink("mnt") && fs::equivalent("/mnt", "mnt"));
		CHECK(fs::is_regular_file("mount.iso") && !fs::is_symlink("mount.iso"));
		CHECK(!fs::is_symlink("/mnt/ISOs"));
		CHECK(!fs::exists("/mnt/ISOs") || (fs::is_directory("/mnt/ISOs") && fs::is_empty("/mnt/ISOs")));
	}

	/** @brief Reject unstaged executables and require an isolated mount tree before mount tests. */
	void testPrivileged(Runner& cli, std::string_view mode) {
		posix::Stat info{};
		CHECK(posix::geteuid() == 0 && posix::stat(".", &info) == 0);
		CHECK(info.st_uid == 0 && (info.st_mode & 07777) == 0700);
		CHECK(cli.app == absoluteName("isocmd-cli") && !fs::is_symlink(cli.app));
		CHECK(fs::equivalent("/proc/self/exe", "isocmd-cli-tests"));
		if (mode == "validation") {
			CHECK(fs::is_character_file("/dev/null") && !fs::exists("/sys/block/null"));
			writeFile("valid-name.iso", "fixture");
			fs::create_symlink("valid-name.iso", "linked.iso");
			writeFile("empty.iso", "");
			writeFile("wrong.txt", "fixture");
			validation(cli, false);
			validation(cli, true);
			return;
		}
		CHECK(mode == "mount");
		checkMountIsolation();
		fs::create_directories("/mnt/ISOs");
		fs::create_directory("empty-mount-input");
		writeFile("bad.iso", "not an ISO");
		writeFile("wrong-mount.txt", "wrong extension");
		mountInputs(cli);
		const auto point = mountBatch(cli);
		invalidUnmounts(cli);
		silentMounts(cli, point);
	}
} // namespace isocmd_tests::cli
