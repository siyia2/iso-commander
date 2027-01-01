// SPDX-License-Identifier: GPL-3.0-or-later

/** @file elevation.cpp
 * @brief Verify batch boundaries without privileges, devices or a subprocess.
 */
#include "../common/testHarness.h"

import isocmd.backend.platform.elevation;
import isocmd.frontend.tui.ops.shared.elevation;
import isocmd.backend.config.settings;

namespace isocmd_tests {
	/** @brief Resolve the unit binary and reject missing input without spawning sudo. */
	static void checkPlatformHandoff() {
		const elevation::platform::Executable program;
		CHECK(program.path.starts_with("/proc/") && program.path.ends_with("/exe"));
		CHECK(!program.path.starts_with("/proc/self/"));
		CHECK(std::filesystem::equivalent(program.path, "/proc/self/exe"));
		CHECK(std::filesystem::equivalent(program.localBuild(), "/proc/self/exe"));
		CHECK(program.submit("mount", {}, {}) == -1);
		CHECK(!elevation::platform::readPayload());
	}

	/** @brief Preserve literal filenames and reject partial, malformed and misrouted selections. */
	void elevationBatch() {
		using namespace elevation;
		checkPlatformHandoff();
		const Paths files{"/tmp/-o.iso", "/tmp/quotes '\" $()\nspace.IsO"};
		auto payload = encode(files);
		const auto batch = decode("mount", payload);
		CHECK(batch && batch->paths == files);
		CHECK(batch->settings.at("checksum_verification") == (write2usbChecksumEnabled() ? "on" : "off"));
		CHECK(batch->settings.at("buffered_writes") == (write2usbBufferedEnabled() ? "on" : "off"));
		CHECK(!batch->settings.contains("auto_import"));
		CHECK(decode("write2usb", payload));
		CHECK(!decode("umount", payload));
		CHECK(!decode("rm", payload));
		CHECK(!decode("mount", encode({})));
		CHECK(!decode("mount", encode({"/tmp/a.iso", "relative.iso"})));
		CHECK(!decode("write2usb", encode({"/dev/sda"})));
		CHECK(!decode("mount", encode({std::string("/a\0b.iso", 8)})));
		CHECK(decode("umount", encode({"/mnt/ISOs/test~abcde"})));
		for (const auto path : {"/", "/mnt/ISOs/..", "/mnt/ISOs/", "/mnt/ISOs/a/b", "/mnt/ISOs2/a"}) {
			CHECK(!decode("umount", encode({path})));
		}
		payload.pop_back();
		CHECK(!decode("mount", payload));
		payload.push_back('\0');
		payload.front() = '!';
		CHECK(!decode("mount", payload));
		const Paths large(30000, std::string("/tmp/") + std::string(96, 'a') + ".iso");
		const auto many = decode("mount", encode(large));
		CHECK(many && many->paths == large);
	}
} // namespace isocmd_tests
