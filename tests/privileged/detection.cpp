// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file detection.cpp
 * @brief Checks which filesystem type, offset and size limit mountIsoFiles() requests.
 *
 * libmount calls are intercepted with --wrap, so no filesystem driver, loop
 * device or formatting tool is needed. Root is required by mountIsoFiles().
 */

#include <libmount/libmount.h>
#include "../common/testHarness.h"

import isocmd.backend.infra.cancellation;
import isocmd.backend.ops.mounts.mount;
import isocmd.backend.ops.mounts.paths;

namespace {
	struct Request {
		bool capturing = false;
		int mounts = 0;
		std::string options, fstype, pattern;
	} request;
} // namespace

int windowsTestMount(libmnt_context*);

extern "C" {
	int __real_mnt_context_mount(libmnt_context*);
	int __real_mnt_context_set_options(libmnt_context*, const char*);
	int __real_mnt_context_set_fstype(libmnt_context*, const char*);
	int __real_mnt_context_set_fstype_pattern(libmnt_context*, const char*);

	int __wrap_mnt_context_mount(libmnt_context* ctx) {
		if (!request.capturing) {
			return windowsTestMount(ctx);
		}
		++request.mounts;
		return -1; // Never touch the kernel. The application removes its mount directory.
	}
	int __wrap_mnt_context_set_options(libmnt_context* ctx, const char* value) {
		if (request.capturing) {
			request.options = value ? value : "";
		}
		return __real_mnt_context_set_options(ctx, value);
	}
	int __wrap_mnt_context_set_fstype(libmnt_context* ctx, const char* value) {
		if (request.capturing) {
			request.fstype = value ? value : "";
		}
		return __real_mnt_context_set_fstype(ctx, value);
	}
	int __wrap_mnt_context_set_fstype_pattern(libmnt_context* ctx, const char* value) {
		if (request.capturing) {
			request.pattern = value ? value : "";
		}
		return __real_mnt_context_set_fstype_pattern(ctx, value);
	}
}

namespace isocmd_tests {
	namespace {
		void be32(std::string& image, std::size_t at, std::uint32_t value) {
			for (int i = 0; i < 4; ++i) {
				image[at + i] = static_cast<char>(value >> (24 - 8 * i));
			}
		}
		void le(std::string& image, std::size_t at, std::uint64_t value, int width) {
			for (int i = 0; i < width; ++i) {
				image[at + i] = static_cast<char>(value >> (8 * i));
			}
		}
		std::string blank(std::size_t size = 128 * 1024) { return std::string(size, '\0'); }
		void put(std::string& image, std::size_t at, std::string_view bytes) {
			image.replace(at, bytes.size(), bytes);
		}

		struct ApmSpec {
			std::uint32_t declared = 512, layout = 512, entries = 1, start = 64, count = 16;
		};
		std::string apm(ApmSpec spec = {}) {
			auto image = blank();
			put(image, 0, "ER");
			image[2] = static_cast<char>(spec.declared >> 8);
			image[3] = static_cast<char>(spec.declared);
			put(image, spec.layout, "PM");
			be32(image, spec.layout + 4, spec.entries);
			be32(image, spec.layout + 8, spec.start);
			be32(image, spec.layout + 12, spec.count);
			put(image, std::size_t{spec.start} * spec.layout + 1024, "H+");
			return image;
		}

		struct GptSpec {
			std::uint32_t sector = 512, entries = 4, entrySize = 128, index = 0;
			std::uint64_t first = 64, last = 79;
		};
		std::string gpt(GptSpec spec = {}) {
			auto image = blank(512 * 1024);
			const std::size_t header = spec.sector, table = 2 * std::size_t{spec.sector};
			put(image, header, "EFI PART");
			le(image, header + 72, 2, 8);
			le(image, header + 80, spec.entries, 4);
			le(image, header + 84, spec.entrySize, 4);
			const auto entry = table + spec.index * std::size_t{128};
			put(image, entry, "AAAAAAAAAAAAAAAA"); // Any nonzero type GUID.
			le(image, entry + 32, spec.first, 8);
			le(image, entry + 40, spec.last, 8);
			put(image, 64 * std::size_t{spec.sector} + 1024, "H+");
			return image;
		}

		struct Case {
			std::string name, image;
			std::string type; // "iso", "hfsplus", "hfs" or "" when the image must be rejected.
			std::string options = "loop,ro,nosuid,nodev";
		};

		std::vector<Case> cases() {
			std::vector<Case> list;
			const auto add = [&](std::string name, std::string image, std::string type,
				std::string options = "loop,ro,nosuid,nodev") {
				list.push_back({std::move(name), std::move(image), std::move(type), std::move(options)});
			};

			auto iso = blank();
			put(iso, 32768, "\x01" "CD001");
			add("iso9660", iso, "iso");
			auto hybrid = iso;
			put(hybrid, 1024, "H+");
			add("hybrid iso and hfs+", hybrid, "iso");
			for (const std::string id : {"BEA01", "NSR02", "NSR03", "TEA01"}) {
				for (const std::size_t stride : {2048, 4096}) {
					auto udf = blank();
					put(udf, 32768 + stride + 1, id);
					add("udf " + id + " stride " + std::to_string(stride), udf, "iso");
				}
			}

			for (const std::string sig : {"H+", "HX"}) {
				auto bare = blank(8192);
				put(bare, 1024, sig);
				add("bare " + sig, bare, "hfsplus");
				auto wrapper = blank(8192);
				put(wrapper, 1024, "BD");
				put(wrapper, 1024 + 124, sig);
				add("hfs wrapper " + sig, wrapper, "hfsplus");
			}
			auto classic = blank(8192);
			put(classic, 1024, "BD");
			add("classic hfs", classic, "hfs");

			const std::string at32k = "loop,ro,nosuid,nodev,offset=32768,sizelimit=8192";
			add("apm 512", apm(), "hfsplus", at32k);
			add("apm 1024", apm({.declared = 1024, .layout = 1024, .start = 32, .count = 8}), "hfsplus", at32k);
			add("apm 2048", apm({.declared = 2048, .layout = 2048, .start = 16, .count = 4}), "hfsplus", at32k);
			add("apm 4096", apm({.declared = 4096, .layout = 4096, .start = 8, .count = 2}), "hfsplus", at32k);
			add("apm wrong declared size", apm({.declared = 512, .layout = 2048, .start = 16, .count = 4}), "hfsplus", at32k);
			add("apm invalid declared size", apm({.declared = 777}), "hfsplus", at32k);
			add("apm huge entry count", apm({.entries = 0xffffffffu}), "hfsplus", at32k);
			add("apm partition past end", apm({.count = 0x100000}), "hfsplus", "loop,ro,nosuid,nodev,offset=32768");
			add("apm zero length", apm({.count = 0}), "hfsplus", "loop,ro,nosuid,nodev,offset=32768");
			auto outside = apm();
			be32(outside, 512 + 8, 0x100000);
			add("apm start past end", outside, "");
			auto noEntry = apm();
			put(noEntry, 512, "XX");
			add("apm without entries", noEntry, "");

			add("gpt 512", gpt(), "hfsplus", at32k);
			add("gpt 4096", gpt({.sector = 4096}), "hfsplus", "loop,ro,nosuid,nodev,offset=262144,sizelimit=65536");
			add("gpt after empty entries", gpt({.index = 2}), "hfsplus", at32k);
			add("gpt partition past end", gpt({.last = 1u << 20}), "hfsplus", "loop,ro,nosuid,nodev,offset=32768");
			add("gpt last before first", gpt({.first = 64, .last = 63}), "");
			add("gpt entry size too small", gpt({.entrySize = 47}), "");
			add("gpt entry size too large", gpt({.entrySize = 4097}), "");
			add("gpt no entries", gpt({.entries = 0}), "");
			add("gpt entry beyond count", gpt({.entries = 2, .index = 2}), "");
			auto farTable = gpt();
			le(farTable, 512 + 72, 1u << 20, 8);
			add("gpt table past end", farTable, "");
			add("gpt truncated before table", gpt().substr(0, 2048), "");

			add("empty", "", "");
			add("under 2048 bytes", std::string(2047, 'x'), "");
			add("no signature", blank(), "");
			auto nearMiss = blank();
			put(nearMiss, 32768, "\x02" "CD001");
			add("iso supplementary descriptor only", nearMiss, "");
			return list;
		}

		/** @brief Exercise one fixture and check the captured mount request and cleanup. */
		bool checkDetectionCase(const Case& item, const std::string& file) {
			writeFile(file, item.image);
			std::atomic<std::size_t> done{0}, failed{0}, skipped{0};
			request = {};
			request.capturing = true;
			GlobalState::g_operationCancelled = false;
			mountIsoFiles({file}, &done, &failed, &skipped, false, nullptr);
			request.capturing = false;
			const bool accepted = !item.type.empty();
			bool ok = done == 0 && failed == 1 && skipped == 0 && request.mounts == (accepted ? 1 : 0) &&
				!fs::exists(buildMountPoint(file));
			if (ok && accepted) {
				const bool iso = item.type == "iso";
				ok = request.options == item.options && request.fstype == (iso ? "" : item.type) &&
					request.pattern == (iso ? "udf,iso9660" : "");
			}
			return ok;
		}
	} // namespace

	/** @brief Run every detection fixture through the production mount entry point. */
	int detectionTest() {
		const char* env = std::getenv("ISOCMD_TEST_SANDBOX");
		if (!env || posix::geteuid() != 0 || fs::current_path() != fs::canonical(env)) {
			std::cerr << "FAIL: mount detection requires the privileged sandbox\n";
			return 2;
		}
		const fs::path dir = fs::current_path() / "detection";
		fs::create_directory(dir);
		std::size_t failures = 0;
		const auto list = cases();
		for (std::size_t i = 0; i < list.size(); ++i) {
			const auto& item = list[i];
			const auto file = (dir / ("case" + std::to_string(i) + ".iso")).string();
			const bool ok = checkDetectionCase(item, file);
			if (!ok) {
				++failures;
				std::cerr << std::format("FAIL: detection '{}': mounts={} options='{}' fstype='{}' pattern='{}'\n",
					item.name, request.mounts, request.options, request.fstype, request.pattern);
			}
		}
		std::cout << std::format("mount detection: {}/{} cases passed\n", list.size() - failures, list.size());
		return failures ? 1 : 0;
	}
} // namespace isocmd_tests
