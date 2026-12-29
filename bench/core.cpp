// SPDX-License-Identifier: GPL-3.0-or-later

/** @file core.cpp
 * @brief Local release benchmarks linked to ISO Commander's production backends.
 */

import std;
#if __has_include("modules/isocmd/backend/config/paths.cppm")
import isocmd.backend.platform.posix;
import isocmd.backend.config.paths;
import isocmd.backend.converters.api;
import isocmd.backend.converters.daa2iso;
import isocmd.backend.database.storage;
#if __has_include("modules/isocmd/backend/database/bgImport.cppm") && __has_include("modules/isocmd/backend/infra/refreshState.cppm")
#define BENCH_BG_IMPORT
import isocmd.backend.database.bgImport;
import isocmd.backend.infra.refreshState;
#endif
import isocmd.backend.filter.query;
import isocmd.backend.text.sort;
import isocmd.backend.threadpool.threadpool;
import isocmd.backend.write2usb.iso.detection;
import isocmd.backend.write2usb.support.checksum;
#if __has_include("modules/isocmd/frontend/tui/selection/pending.cppm") && __has_include("modules/isocmd/backend/search/images/discovery.cppm")
#define BENCH_INTERACTIVE_BACKENDS
import isocmd.backend.config.display;
import isocmd.backend.ops.shared.results;
import isocmd.backend.ops.mounts.paths;
import isocmd.frontend.util.display.diagnostics;
import isocmd.frontend.util.editor.lineEditor;
import isocmd.backend.selection.state;
import isocmd.frontend.tui.selection.pending;
import isocmd.backend.search.images.cache;
import isocmd.backend.search.images.discovery;
import isocmd.backend.search.reporting;
import isocmd.backend.converters.shared.imageFormat;
#endif
#else
import isocmd.platform.posix;
import isocmd.infra.paths;
import isocmd.converters.daa2iso;
import isocmd.filter.backend.filterQuery;
import isocmd.util.sort;
import isocmd.threadpool.threadpool;
#if __has_include("modules/isocmd/converters/api.cppm")
import isocmd.converters.api;
import isocmd.database.ops;
import isocmd.write2usb.isoDetection;
import isocmd.write2usb.util.checksum;
#else
import isocmd.converters.converterApi;
import isocmd.database.databaseOps;
import isocmd.write2usb.detection.isoDetection;
import isocmd.write2usb.writer.checksum;
#endif
#endif

namespace {
	using Clock = std::chrono::steady_clock;
	using Rows = std::vector<std::string>;
	using namespace std::string_view_literals;
	constexpr std::size_t mib = 1024 * 1024;

	/** @brief Keep validation active in optimized builds. */
	void require(bool ok, std::string_view reason) {
		if (!ok) {
			throw std::runtime_error(std::string(reason));
		}
	}

	/** @brief Return integer picoseconds in the same format as the USB driver. */
	template<class Work>
	long long timed(Work work) {
		const auto start = Clock::now();
		work();
		const auto elapsed = Clock::now() - start;
		return std::chrono::duration_cast<std::chrono::duration<long long, std::pico>>(elapsed).count();
	}

	/** @brief Finish writing a fixture before starting a measurement. */
	void put(const std::filesystem::path& path, std::string_view bytes) {
		std::ofstream out(path, std::ios::binary);
		out.write(bytes.data(), bytes.size());
		out.close();
		require(out.good(), "fixture write failed");
	}

	/** @brief Compare every output block without retaining a second large buffer. */
	void checkBlocks(const std::filesystem::path& path, const std::string& block, int count) {
		require(std::filesystem::file_size(path) == block.size() * count, "incorrect output size");
		std::ifstream in(path, std::ios::binary);
		std::string got(block.size(), '\0');
		for (int i = 0; i < count; ++i) {
			in.read(got.data(), got.size());
			require(in.good() && got == block, "incorrect output bytes");
		}
	}

	/** @brief Construct an independently ordered natural-sort reference. */
	Rows paths() {
		Rows files;
		files.reserve(100000);
		for (int i = 0; i < 100000; ++i) {
			const std::string family = i % 2 ? "Ubuntu" : "fedora";
			files.push_back("/media/set" + std::to_string(i / 1000) + "/Disc" + std::to_string(i % 1000) +
				"-" + family + (i % 5 ? "-desktop.iso" : "-boot.iso"));
		}
		return files;
	}

	/** @brief Sort a reproducibly shuffled list and compare the entire result. */
	long long sorting() {
		const auto expected = paths();
		auto files = expected;
		std::ranges::shuffle(files, std::mt19937(135));
		getStaticThreadPool();
		const auto elapsed = timed([&] { sortFilesCaseInsensitive(files); });
		require(files == expected, "natural sort mismatch");
		return elapsed;
	}

	/** @brief Check the indices of every match, including negation and case-sensitive queries. */
	long long filtering() {
		const auto files = paths();
		const std::array<std::string, 4> queries{"ubuntu", "fedora&boot", "Ubuntu&!boot", "fedora;ubuntu&boot"};
		std::array<std::vector<std::size_t>, 4> matches, expected;
		for (std::size_t i = 0; i < files.size(); ++i) {
			const bool ubuntu = i % 2, boot = i % 5 == 0;
			const bool hit[] = {ubuntu, !ubuntu && boot, ubuntu && !boot, !ubuntu || boot};
			for (int j = 0; j < 4; ++j) {
				if (hit[j]) {
					expected[j].push_back(i);
				}
			}
		}
		getStaticThreadPool();
		const auto elapsed = timed([&] {
			for (std::size_t j = 0; j < queries.size(); ++j) {
				matches[j] = filterFilesIndices(files, queries[j]);
			}
		});
		require(matches == expected, "filter mismatch");
		return elapsed;
	}

#ifdef BENCH_BG_IMPORT
	/** @brief Time one saved root through worker completion and database persistence. */
	long long backgroundImport() {
		const auto work = std::filesystem::current_path().parent_path().parent_path();
		const auto root = (work / "tree").string();
		require(root.find_first_of(";\r\n") == std::string::npos, "unsupported history path delimiter");
		std::filesystem::create_directories(GlobalState::databaseDirectory);
		put(GlobalState::historyFilePath, root + "\n");
		auto state = std::make_shared<RefreshState>();
		state->workers.isImportRunning = true;
		getStaticThreadPool();
		const auto elapsed = timed([&] {
			std::jthread worker(backgroundDatabaseImport, state);
			worker.join();
		});
		require(!state->workers.isImportRunning.load() && state->workers.activeWorkers.load() == 0,
			"background import did not finish");
		Rows actual, expected;
		loadFromDatabase(actual);
		std::ifstream manifest(work / "import_40k.expected");
		for (std::string line; std::getline(manifest, line);) {
			expected.push_back(line);
		}
		std::ranges::sort(actual);
		require(manifest.eof() && expected.size() == 400 && actual == expected, "background import mismatch");
		return elapsed;
	}
#endif

	/** @brief Seed exactly 10000 rows. Load uses 1040000 bytes including newlines. */
	long long database(std::string_view action) {
		const bool load = action == "database_load", merge = action == "database_merge";
		Rows expected;
		std::string seed;
		for (int i = 0; i < (merge ? 12000 : 10000); ++i) {
			std::string row = "/media/" + std::to_string(i) + "/";
			row.resize(load ? 99 : 59, 'a');
			row += ".iso";
			expected.push_back(row);
			if (i < 10000) {
				seed += row + '\n';
			}
		}
		std::filesystem::create_directories(GlobalState::databaseDirectory);
		put(GlobalState::databaseFilePath, seed);
		Rows actual;
#ifdef BENCH_LEGACY_DATABASE
		bool saved = false, added = false;
#else
		DatabaseSaveResult saved;
#endif
		const auto elapsed = timed([&] {
			if (load) {
				loadFromDatabase(actual);
			} else {
#ifdef BENCH_LEGACY_DATABASE
				saved = saveToDatabase(expected, &added);
#else
				saved = saveToDatabase(expected);
#endif
			}
		});
		if (!load) {
#ifdef BENCH_LEGACY_DATABASE
			require(saved == merge && added == merge, "incorrect legacy database result");
#else
			require(saved.status == (merge ? DatabaseSaveStatus::Updated : DatabaseSaveStatus::Unchanged) &&
				saved.added == (merge ? 2000u : 0u), "incorrect database result");
#endif
			loadFromDatabase(actual);
		}
		require(actual == expected, "database rows mismatch");
		return elapsed;
	}

#ifdef BENCH_INTERACTIVE_BACKENDS
	/** @brief Resolve staged paths after list reordering and verify compressed source indices. */
	long long pendingSelection() {
		auto source = paths();
		SelectionViewState state;
		state.isoPending.source = &source;
		for (std::size_t i = 0; i < source.size(); i += 100) {
			state.isoPending.paths.push_back(source[i]);
		}
		const auto staged = state.isoPending.paths;
		std::ranges::reverse(source);
		Rows expected;
		for (std::size_t i = 100; i <= source.size(); i += 100) {
			expected.push_back(std::to_string(i));
		}
		bool active = false;
		const auto elapsed = timed([&] {
			for (int i = 0; i < 10; ++i) {
				active = syncIsoPendingDisplay(state, false);
			}
		});
		require(active && state.hasPendingSelection && state.pendingIndices == expected &&
			state.isoPending.paths == staged, "pending selection mismatch");
		return elapsed;
	}

	/** @brief Exercise the real cache update with overlapping and new discoveries. */
	long long imageCacheMerge() {
		auto& cache = imageCaches.entry(ImageFormat::Mdf).files;
		std::unordered_set<std::string> discovered;
		Rows expected;
		for (int i = 0; i < 120000; ++i) {
			auto path = "/media/images/disc" + std::to_string(i) + ".mdf";
			expected.push_back(path);
			if (i < 100000) cache.push_back(path);
			if (i >= 80000) discovered.insert(path);
		}
		std::filesystem::create_directory("scan");
		const Rows roots{std::filesystem::absolute("scan").string()};
		int previous = 0;
		std::atomic<std::size_t> total{};
		Rows actual;
		getStaticThreadPool();
		const auto elapsed = timed([&] {
			actual = discoverAndCacheImageFiles(roots, discovered, previous, ImageFormat::Mdf, {}, total);
		});
		require(previous == 100000 && actual == cache, "image cache snapshot mismatch");
		std::ranges::sort(actual);
		std::ranges::sort(expected);
		require(actual == expected, "image cache merge mismatch");
		return elapsed;
	}

	/** @brief Support both the reference and pointer cleanup APIs. */
	template<class R> void cleanupRows(R& rows) {
		if constexpr (requires { removeNonExistentPathsFromDatabase(rows); }) {
			removeNonExistentPathsFromDatabase(rows);
		} else {
			removeNonExistentPathsFromDatabase(&rows);
		}
	}

	/** @brief Validate up to 10,000 rows, pruning missing files and file symlinks. */
	long long databaseCleanup() {
		Rows expected, actual;
		std::string seed;
		std::filesystem::create_directories(GlobalState::databaseDirectory);
		std::filesystem::create_directory("i");
		const auto root = std::filesystem::absolute("i");
		// Fit complete ten-row groups to preserve the missing/symlink ratio.
		int count = 0;
		for (; count < 10000; count += 10) {
			std::size_t bytes = 0;
			for (int i = count; i < count + 10; ++i) {
				bytes += (root / (std::to_string(i) + ".iso")).string().size() + 1;
			}
			if (bytes > GlobalState::maxDatabaseSize - seed.size()) break;
			for (int i = count; i < count + 10; ++i) {
				seed += (root / (std::to_string(i) + ".iso")).string() + '\n';
			}
		}
		require(count >= 10, "cleanup fixture cannot fit a complete group");
		if (count < 10000 && std::getenv("BENCH_REPORT_FIXTURE")) {
			std::cerr << "Cleanup fixture: " << count << " entries (database size limit)\n";
		}
		for (int i = 0; i < count; ++i) {
			const auto path = root / (std::to_string(i) + ".iso");
			if (i % 10 == 0) continue;
			if (i % 10 == 1) {
				std::filesystem::create_symlink(root / "2.iso", path);
			} else {
				put(path, "");
				expected.push_back(path.string());
			}
		}
		require(seed.size() <= GlobalState::maxDatabaseSize, "cleanup fixture exceeds database limit");
		put(GlobalState::databaseFilePath, seed);
		getStaticThreadPool();
		const auto elapsed = timed([&] { cleanupRows(actual); });
		actual.clear();
		loadFromDatabase(actual);
		require(actual == expected, "database cleanup mismatch");
		require(std::filesystem::is_symlink(root / "1.iso") && std::filesystem::exists(root / "2.iso"),
			"cleanup modified source files");
		return elapsed;
	}

	/** @brief Sort unique basenames whose directory order differs from filename order. */
	long long filenameSorting() {
		Rows expected;
		for (int i = 0; i < 100000; ++i) {
			expected.push_back("/media/set" + std::to_string(99999 - i) + "/Disc" + std::to_string(i) + ".iso");
		}
		auto actual = expected;
		std::ranges::shuffle(actual, std::mt19937(135));
		getStaticThreadPool();
		displayConfig::toggleNamesOnly = true;
		const auto elapsed = timed([&] { sortFilesCaseInsensitive(actual); });
		displayConfig::toggleNamesOnly = false;
		require(actual == expected, "filename sort mismatch");
		return elapsed;
	}
#endif

	/** @brief CRC-64/ECMA reference calculated independently for repeated bytes 0 through 255. */
	long long checksum() {
		std::string data(512 * mib, '\0');
		for (std::size_t i = 0; i < data.size(); ++i) {
			data[i] = static_cast<char>(i & 255);
		}
		usb_verify::Checksum64 crc;
		const auto elapsed = timed([&] { crc.update(data.data(), data.size()); });
		require(crc.value == 0x0c332d11d1970806ULL, "CRC-64 mismatch");
		return elapsed;
	}

	/** @brief Include submission, scheduling and retrieval of all 100000 results. */
	long long tasks() {
		ThreadPool pool(8);
		std::vector<std::future<int>> jobs;
		jobs.reserve(100000);
		std::vector<int> values(100000);
		const auto elapsed = timed([&] {
			for (int i = 0; i < 100000; ++i) {
				jobs.push_back(pool.enqueue([i] { return i + 1; }));
			}
			for (int i = 0; i < 100000; ++i) {
				values[i] = jobs[i].get();
			}
			pool.waitAllTasksCompleted();
		});
		for (int i = 0; i < 100000; ++i) {
			require(values[i] == i + 1, "incorrect thread pool result");
		}
		return elapsed;
	}

	/** @brief Scan the full 8 MiB Windows detection window for both a hit and a miss. */
	long long detection() {
		std::string image(8 * mib, '\0');
		image.replace(32768, 6, "\001CD001", 6);
		image.replace(40000, 7, "bootmgr");
		put("plain.iso", image);
		image.replace(image.size() - 8, 8, "boot.wim");
		put("windows.iso", image);
		const int a = posix::open("plain.iso", posix::kO_RDONLY);
		const int b = posix::open("windows.iso", posix::kO_RDONLY);
		require(a >= 0 && b >= 0, "cannot open detection inputs");
		bool hit = false, miss = false;
		const auto elapsed = timed([&] {
			hit = iso_detect::hasIso9660OrUdfDescriptor(b) && iso_detect::hasWindowsInstallSignatures(b, image.size());
			miss = iso_detect::hasIso9660OrUdfDescriptor(a) && !iso_detect::hasWindowsInstallSignatures(a, image.size());
		});
		posix::close(a);
		posix::close(b);
		require(hit && miss, "Windows classification mismatch");
		return elapsed;
	}
} // namespace

namespace {
	/** @brief Encode little-endian fixture fields without production parsers. */
	void field(std::string& data, std::size_t offset, std::uint64_t value, int width = 4) {
		for (int i = 0; i < width; ++i) {
			data.at(offset + i) = static_cast<char>(value >> (8 * i));
		}
	}

	/** @brief Decode the existing independent compressed test vectors. */
	std::string fromHex(std::string_view hex) {
		auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
		std::string data;
		for (std::size_t i = 0; i < hex.size(); i += 2) {
			data += static_cast<char>(16 * digit(hex[i]) + digit(hex[i + 1]));
		}
		return data;
	}

	/** @brief DAA v1.00 with 512 compressed 16 KiB chunks from tests/converters/daa.cpp. */
	std::string daaFixture() {
		const auto block = fromHex(
			"edc8b10d80200000304fe11d26062e20911013230626aec72f9cdab131a7306a1b75ceab3fe12debeee53c76f4de7befbdf7de7befbdf7de7befbdf7de7befbdf7de7befbdf7de7befbdf7de7befbdf7de7beffd6fff01");
		std::string archive(76 + 512 * 3, '\0');
		archive.replace(0, 3, "DAA");
		field(archive, 16, 76);
		field(archive, 20, 0x100);
		field(archive, 24, archive.size());
		field(archive, 28, 1);
		field(archive, 36, 16384);
		field(archive, 40, 8 * mib, 8);
		for (int i = 0; i < 512; ++i) {
			field(archive, 77 + 3 * i, block.size(), 2);
			archive += block;
		}
		field(archive, 48, archive.size(), 8);
		std::uint32_t crc = 0xffffffffu;
		for (unsigned char c : std::string_view(archive).substr(0, 72)) {
			crc ^= c;
			for (int i = 0; i < 8; ++i) {
				crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
			}
		}
		field(archive, 72, ~crc);
		return archive;
	}

	/** @brief UIF v2 with 4096 compressed sectors from tests/converters/uif.cpp. */
	std::string uifFixture() {
		const auto block = fromHex("789c73721a05a360148c8251300a46c14803008bcf101f");
		std::string table(4096 * 24, '\0'), archive;
		for (int i = 0; i < 4096; ++i) {
			const auto offset = i * 24;
			field(table, offset, archive.size(), 8);
			field(table, offset + 8, block.size());
			field(table, offset + 12, i);
			field(table, offset + 16, 1);
			field(table, offset + 20, 5);
			archive += block;
		}
		std::string header(16, '\0'), footer(64, '\0');
		header.replace(0, 4, "blhr");
		field(header, 4, table.size() + 8);
		field(header, 12, 4096);
		footer.replace(0, 4, "bbis");
		field(footer, 4, 64);
		field(footer, 8, 2, 2);
		field(footer, 10, 8, 2);
		field(footer, 16, 4096);
		field(footer, 20, 2048);
		field(footer, 28, archive.size(), 8);
		field(footer, 36, header.size() + table.size() + footer.size());
		return archive + header + table + footer;
	}

	/** @brief Include container parsing and ISO output and verify the complete decoded payload. */
	long long decode(bool daa) {
		const std::string source = daa ? "sample.daa" : "sample.uif";
		const std::string dest = "decoded.iso";
		put(source, daa ? daaFixture() : uifFixture());
		std::atomic<std::size_t> bytes{};
		bool success = false;
		const auto elapsed = timed([&] {
			success = daa ? convertDaaToIso(source, dest, &bytes) : convertUifToIso(source, dest, &bytes);
		});
		require(success && bytes == 8 * mib, "decode failed");
		if (daa) {
			std::string expected;
			while (expected.size() < 16384) {
				expected += "ISO regression payload\0\xff"sv;
			}
			expected.resize(16384);
			checkBlocks(dest, expected, 512);
		} else {
			checkBlocks(dest, std::string(2048, 'B'), 4096);
		}
		return elapsed;
	}

#ifdef BENCH_INTERACTIVE_BACKENDS
	/** @brief Exercise production verbose ordering with mixed-case messages. */
	long long verboseSorting() {
		std::vector<std::string> expected, actual;
		for (int i = 0; i < 20000; ++i) {
			auto text = std::string(i % 2 ? "Failed /Disc" : "failed /disc") + std::to_string(i);
			verboseResults.addFailure(text);
			expected.push_back(std::move(text));
		}
		auto folded = [](std::string value) {
			for (auto& c : value) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
			return value;
		};
		std::sort(expected.begin(), expected.end(), [&](const auto& a, const auto& b) {
			return std::pair{folded(a), a} < std::pair{folded(b), b};
		});
		actual.reserve(expected.size());
		const auto elapsed = timed([&] {
			forEachResultLine(MountRecKind::Failed, [&](std::string_view line) { actual.emplace_back(line); });
		});
		require(actual == expected, "verbose ordering mismatch");
		verboseResults.clear();
		return elapsed;
	}

	/** @brief Measure the candidate processing stage of Tab completion. */
	long long tabCompletion() {
		std::vector<std::string> candidates, expected, actual;
		for (int i = 0; i < 10000; ++i) {
			auto name = "disc-" + std::to_string(i) + ".iso";
			expected.push_back(name);
			candidates.push_back(name);
			candidates.push_back(std::move(name));
		}
		std::reverse(candidates.begin(), candidates.end());
		std::sort(expected.begin(), expected.end());
		expected.insert(expected.begin(), "disc-");
		const auto elapsed = timed([&] { actual = editorCompletionMatches(std::move(candidates)); });
		require(actual == expected, "completion candidates mismatch");
		return elapsed;
	}
#endif

	/** @brief Select one benchmark per process so failures cannot affect subsequent samples. */
	long long run(std::string_view action) {
		const std::pair<std::string_view, long long (*)()> cases[] = {
#ifdef BENCH_INTERACTIVE_BACKENDS
			{"verbose_sort", verboseSorting}, {"tab_completion", tabCompletion},
			{"pending_selection", pendingSelection}, {"image_cache_merge", imageCacheMerge},
			{"database_cleanup", databaseCleanup}, {"filename_sort_100k", filenameSorting},
#endif
#ifdef BENCH_BG_IMPORT
			{"bg_import_40k", backgroundImport},
#endif
			{"sort_100k", sorting}, {"filter_100k", filtering},
			{"threadpool", tasks}, {"windows_detection", detection}, {"crc64_512m", checksum},
			{"daa_decode", [] { return decode(true); }}, {"uif_decode", [] { return decode(false); }}
		};
		for (const auto& [name, work] : cases) {
			if (name == action) {
				return work();
			}
		}
		require(action == "database_load" || action == "database_merge" || action == "database_unchanged",
			"unknown benchmark");
		return database(action);
	}

	/** @brief Skip workloads whose CPU features or backend APIs are unavailable. */
	bool benchmarkUnavailable(std::string_view action) {
		if (action == "crc64_512m" && !(__builtin_cpu_supports("pclmul") && __builtin_cpu_supports("ssse3"))) {
			return true;
		}
#ifndef BENCH_BG_IMPORT
		if (action == "bg_import_40k") {
			return true;
		}
#endif
#ifndef BENCH_INTERACTIVE_BACKENDS
		if (action == "verbose_sort" || action == "tab_completion" || action == "pending_selection" || action == "image_cache_merge" ||
			action == "database_cleanup" || action == "filename_sort_100k") {
			return true;
		}
#endif
		return false;
	}
} // namespace

/** @brief Refuse to operate outside a new, private sample directory. */
int main(int argc, char** argv) {
	try {
		require(argc == 2 && posix::geteuid() != 0, "use bench/run.sh as a regular user");
		const auto parent = std::filesystem::current_path();
		const auto home = parent / "sample-home";
		require(std::getenv("HOME") && std::filesystem::path(std::getenv("HOME")) == home &&
			GlobalState::databaseFilePath == (home / ".local/share/isocmd/database/iso_commander_database.txt").string() &&
			std::filesystem::create_directory(home), "expected a fresh benchmark HOME");
		std::filesystem::current_path(home);
		const std::string_view action = argv[1];
		if (benchmarkUnavailable(action)) {
			return 77;
		}
		const auto elapsed = run(action);
		require(elapsed > 0, "invalid elapsed time");
		std::cout << elapsed << '\n';
	} catch (const std::exception& e) {
		std::cerr << "Benchmark failed: " << e.what() << '\n';
		return 1;
	}
}
