// SPDX-License-Identifier: GPL-3.0-or-later

/** @file descriptors.cpp
 * @brief Parse track positions without opening filenames supplied by a descriptor.
 * @see https://psx-spx.consoledev.net/cdromfileformats/
 * @see https://github.com/aaru-dps/Aaru/tree/devel/Aaru.Images/BlindWrite4
 * @see https://github.com/aaru-dps/Aaru/tree/devel/Aaru.Images/BlindWrite5
 */
module isocmd.backend.converters.shared.descriptors;

import std;
import isocmd.backend.platform.posix;
import isocmd.backend.infra.cancellation;
import isocmd.backend.converters.decoding.sessions;
import isocmd.backend.converters.decoding.legacySector;

namespace isocmd_descriptors {
	namespace {
		using isocmd_sessions::Image;
		using U64 = std::uint64_t;
		using View = std::string_view;

		/** @brief Stop parsing on an unsupported record or a truncated field. */
		struct Invalid {};

		void require(bool valid) {
			if (!valid) {
				throw Invalid{};
			}
		}

		/** @brief Bounds-checked little-endian fields and variable-length strings. */
		struct Table {
			View data;
			std::size_t pos = 0;

			View slice(U64 start, U64 size) const {
				require(start <= data.size() && size <= data.size() - start);
				return data.substr(start, size);
			}

			Table take(U64 size) {
				const auto part = slice(pos, size);
				pos += size;
				return {part};
			}

			U64 at(U64 start, unsigned size = 4) const {
				const auto bytes = slice(start, size);
				U64 result = 0;
				for (unsigned i = size; i; --i) {
					result = result * 256 + static_cast<unsigned char>(bytes[i - 1]);
				}
				return result;
			}

			U64 next(unsigned size = 4) { return take(size).at(0, size); }
			void skipString() { take(next()); }
		};

		/** @brief A same-stem regular file with a bounded descriptor size. */
		std::optional<std::string> loadTable(const std::filesystem::path& path) {
			const auto fd = posix::open(path.c_str(), posix::kO_RDONLY | posix::kO_CLOEXEC |
				posix::kO_NOFOLLOW | posix::kO_NONBLOCK);
			if (fd < 0) {
				require(posix::error() == posix::kENOENT);
				return {};
			}
			struct Close {
				int fd;
				~Close() { posix::close(fd); }
			} close{fd};
			posix::Stat st{};
			require(!posix::fstat(fd, &st) && posix::isRegular(st.st_mode) &&
				st.st_size > 0 && st.st_size <= 4 * 1024 * 1024);
			std::string data(st.st_size, '\0');
			for (std::size_t pos = 0; pos < data.size();) {
				const auto n = posix::read(fd, data.data() + pos, data.size() - pos);
				if (n < 0 && posix::error() == posix::kEINTR) {
					continue;
				}
				require(n > 0);
				pos += n;
			}
			return data;
		}

		/** @brief Bind a data filename to its conventional companion extension. */
		std::string suffix(const std::filesystem::path& path) {
			auto ext = path.extension().string();
			for (auto& ch : ext) {
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			}
			if (ext == ".bin") {
				return ".cue";
			}
			if (ext == ".img") {
				return ".ccd";
			}
			if (ext == ".mdf") {
				return ".mds";
			}
			if (ext == ".bwi" || ext == ".b5i") {
				ext.back() = 't';
				return ext;
			}
			return {};
		}

		/** @brief Match upper and lower case suffixes without enumerating the directory. */
		std::optional<std::string> companion(std::filesystem::path path, std::string ext) {
			if (ext.empty()) {
				return {};
			}
			auto lower = loadTable(path.replace_extension(ext));
			for (auto& ch : ext) {
				ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
			}
			auto upper = loadTable(path.replace_extension(ext));
			require(!lower || !upper || *lower == *upper);
			return lower ? std::move(lower) : std::move(upper);
		}

		/** @brief Parse a decimal or hexadecimal disc field without accepting a partial number. */
		unsigned number(View text) {
			const bool hex = text.starts_with("0X");
			if (hex) {
				text.remove_prefix(2);
			}
			unsigned value{};
			const auto last = text.data() + text.size();
			const auto parsed = std::from_chars(text.data(), last, value, hex ? 16 : 10);
			require(parsed.ec == std::errc{} && parsed.ptr == last && value <= 450000);
			return value;
		}

		unsigned frames(View time) {
			require(time.size() == 8 && time[2] == ':' && time[5] == ':');
			const auto seconds = number(time.substr(3, 2)), frame = number(time.substr(6));
			require(seconds < 60 && frame < 75);
			return (number(time.substr(0, 2)) * 60 + seconds) * 75 + frame;
		}

		/** @brief Physical sector indexes, plus optional absolute addresses from CloneCD. */
		struct Index {
			unsigned mode = 0, stride = 2352, gap = 0, post = 0;
			std::optional<unsigned> zero, one, address;
		};

		/** @brief INDEX 00 occupies the file. PREGAP and POSTGAP occupy only logical addresses. */
		void indexed(const std::vector<Index>& tracks, U64 bytes, Image& image) {
			require(!tracks.empty() && tracks.front().one.has_value());
			U64 physical = 0, added = 0;
			for (std::size_t i = 0; i < tracks.size(); ++i) {
				const auto& t = tracks[i];
				require(t.one && t.zero.value_or(*t.one) <= *t.one && physical <= bytes);
				const auto begin = t.zero.value_or(*t.one);
				if (i == 0) {
					physical = U64(begin) * t.stride;
				} else {
					added += tracks[i - 1].post + t.gap;
				}
				require(physical <= bytes);
				auto end = U64(begin) + (bytes - physical) / t.stride;
				if (i + 1 < tracks.size()) {
					const auto& next = tracks[i + 1];
					require(next.one.has_value());
					end = next.zero.value_or(*next.one);
				} else {
					require((bytes - physical) % t.stride == 0);
				}
				require(end > *t.one);
				const auto base = physical + U64(*t.one - begin) * t.stride;
				const auto lba = t.address ? U64(*t.address) : *t.one + added - *tracks.front().one;
				require(image.add(base, end - *t.one, lba, t.stride, t.mode, bytes));
				physical += (end - begin) * t.stride;
			}
		}

		/** @brief Decode the CUE TRACK type and stored sector width. */
		Index cueType(View type) {
			Index t;
			if (type != "AUDIO") {
				require(type.starts_with("MODE1/") || type.starts_with("MODE2/"));
				t.mode = type[4] - '0';
				t.stride = number(type.substr(6));
				require(t.stride == 2048 || t.stride == 2352 || (t.stride == 2336 && t.mode == 2));
			}
			return t;
		}

		void cueIndex(Index& t, View key, std::istringstream& line) {
			std::string value;
			require(bool(line >> value));
			if (key == "PREGAP") {
				require(!t.one && !t.gap);
				t.gap = frames(value);
			} else if (key == "POSTGAP") {
				require(t.one && !t.post);
				t.post = frames(value);
			} else {
				const auto n = number(value);
				require(bool(line >> value));
				if (!n) {
					require(!t.zero && !t.one);
					t.zero = frames(value);
				} else if (n == 1) {
					require(!t.one);
					t.one = frames(value);
				} else {
					require(t.one && frames(value) >= *t.one);
				}
			}
		}

		/** @brief A single BINARY FILE may contain tracks with different strides. */
		void cue(std::istream& text, const std::string& name, U64 bytes, Image& image) {
			bool bound = false;
			std::vector<Index> tracks;
			for (std::string row; std::getline(text, row);) {
				std::istringstream line(row);
				std::string key, value, type;
				line >> key;
				if (key == "FILE") {
					require(!bound && bool(line >> std::quoted(value) >> type) && value == name && type == "BINARY");
					bound = true;
				} else if (key == "TRACK") {
					require(bound && tracks.size() < 99 && bool(line >> value >> type));
					require(number(value) == tracks.size() + 1);
					tracks.push_back(cueType(type));
				} else if (key == "INDEX" || key == "PREGAP" || key == "POSTGAP") {
					require(!tracks.empty());
					cueIndex(tracks.back(), key, line);
				}
			}
			indexed(tracks, bytes, image);
		}

		void ccdIndex(Index& t, View row) {
			if (row.starts_with("MODE=")) {
				require(t.mode == 3);
				t.mode = number(row.substr(5));
				require(t.mode <= 2);
			} else if (row.starts_with("INDEX0=")) {
				require(!t.zero);
				t.zero = number(row.substr(7));
			} else if (row.starts_with("INDEX1=")) {
				require(!t.one);
				t.one = number(row.substr(7));
			}
		}

		/** @brief Parse CloneCD track indexes separately from absolute TOC positions. */
		void ccd(std::istream& text, U64 bytes, Image& image) {
			std::vector<Index> tracks;
			std::array<std::optional<unsigned>, 100> addresses{};
			unsigned point = 0;
			bool track = false, header = false;
			for (std::string row; std::getline(text, row);) {
				std::erase_if(row, [](unsigned char ch) { return std::isspace(ch); });
				if (row.starts_with("[")) {
					header |= row == "[CLONECD]";
					point = 0;
					track = row.starts_with("[TRACK");
					if (track) {
						require(row.ends_with("]") && tracks.size() < 99);
						require(number(View(row).substr(6, row.size() - 7)) == tracks.size() + 1);
						tracks.emplace_back().mode = 3;
					}
				} else if (row.starts_with("POINT=")) {
					point = number(View(row).substr(6));
				} else if (row.starts_with("PLBA=") && point && point < 100) {
					require(!addresses[point]);
					addresses[point] = number(View(row).substr(5));
				} else if (track) {
					ccdIndex(tracks.back(), row);
				}
			}
			require(header);
			for (std::size_t i = 0; i < tracks.size(); ++i) {
				tracks[i].address = addresses[i + 1];
			}
			indexed(tracks, bytes, image);
		}

		/** @brief Alcohol CD tracks have separate physical offsets and index lengths. */
		void mdsTrack(Table table, Table record, U64 bytes, Image& image) {
			const auto code = record.at(0, 1) & 15;
			require(code >= 9 && code <= 12 && record.at(48) == 1);
			const auto extra = record.at(12);
			require(extra >= 88);
			const auto count = table.at(extra + 4);
			const auto mode = code == 9 ? 0u : code == 10 ? 1u : 2u;
			require(image.add(record.at(40, 8), count, record.at(36), record.at(16, 2), mode, bytes));
		}

		void mds(Table table, U64 bytes, Image& image) {
			require(table.slice(0, 16) == "MEDIA DESCRIPTOR" && table.at(16, 1) == 1 && table.at(18, 2) <= 2);
			const auto sessions = table.at(20, 2);
			require(sessions && sessions <= 99);
			auto pos = table.at(80);
			unsigned number = 1;
			for (unsigned i = 1; i <= sessions; ++i, pos += 24) {
				const Table session{table.slice(pos, 24)};
				require(session.at(8, 2) == i && session.at(12, 2) == number);
				auto start = session.at(20);
				for (unsigned j = 0; j < session.at(10, 1); ++j, start += 80) {
					const Table track{table.slice(start, 80)};
					if (track.at(4, 1) >= 0xa0) {
						continue;
					}
					require(track.at(4, 1) == number++);
					mdsTrack(table, track, bytes, image);
				}
				require(session.at(14, 2) == number - 1);
			}
		}

		/** @brief BlindWrite 4 stores length-prefixed strings around each fixed track record. */
		void bwt(Table table, U64 bytes, Image& image) {
			require(table.take(19).data == "BLINDWRITE TOC FILE");
			table.take(12);
			for (unsigned i = 0; i < 3; ++i) {
				table.skipString();
			}
			const auto count = table.next();
			require(count && count <= 400);
			table.skipString();
			table.skipString();
			table.take(4);
			table.take(table.next(1));
			unsigned number = 1;
			for (unsigned i = 0; i < count; ++i) {
				table.skipString();
				const auto t = table.take(59);
				for (unsigned j = 0; j < 15; ++j) {
					table.skipString();
				}
				const auto point = t.at(19, 1);
				if (!point || point >= 0xa0) {
					continue;
				}
				const auto start = t.at(47), end = t.at(38), adjust = t.at(28);
				require(point == number++ && adjust <= 150 && end > start);
				const auto offset = t.at(0) + (150 - adjust) * 2352;
				require(image.add(offset, end - start, start, 2352, t.at(17, 1), bytes));
			}
		}

		/** @brief Map signed BlindWrite 5 track positions into a single data extent. */
		void b5Track(Table t, Table file, U64 bytes, Image& image) {
			const auto type = t.at(0, 1);
			const auto gap = t.at(22), sectors = t.at(46);
			const auto start = static_cast<std::int32_t>(t.at(42)) + static_cast<std::int64_t>(gap);
			const auto index = start - static_cast<std::int32_t>(file.at(40));
			require(type <= 4 && start >= 0 && index >= 0 && gap < sectors);
			require(U64(index) + sectors - gap <= file.at(44));
			const auto stride = file.at(4) / file.at(44);
			const auto offset = file.at(24) + U64(index) * stride;
			const auto mode = type == 1 ? 0u : type == 2 ? 1u : 2u;
			require(image.add(offset, sectors - gap, start, stride, mode, bytes));
		}

		void b5Session(Table& table, Table file, unsigned seq, U64 bytes, Image& image) {
			const auto session = table.take(16);
			require(session.at(0, 2) == seq && session.at(2, 1));
			auto point = session.at(12, 2);
			for (unsigned i = 0; i < session.at(2, 1); ++i) {
				const auto track = table.take(64);
				if (!track.at(0, 1)) {
					continue;
				}
				table.take(8);
				require(track.at(12, 1) == point++);
				b5Track(track, file, bytes, image);
			}
			require(session.at(14, 2) + 1 == point);
		}

		void b5t(Table table, U64 bytes, Image& image) {
			const auto header = table.take(260);
			require(header.slice(0, 16) == "BWT5 STREAM SIGN");
			const auto sessions = header.at(50, 2);
			require(sessions && sessions <= 99 && !header.at(120) && !header.at(124));
			table.take(header.at(240) + header.at(244) + header.at(104));
			for (unsigned i = 96; i < 104; i += 2) {
				table.take(header.at(i, 2));
			}
			require(table.next() == 1);
			table.skipString();
			const auto file = table.take(52);
			require(file.at(44) && file.at(4) % file.at(44) == 0 && file.at(24) + file.at(4) <= bytes);
			table.take(file.at(48) + 4);
			for (unsigned i = 1; i <= sessions; ++i) {
				b5Session(table, file, i, bytes, image);
			}
			table.take(header.at(256) + 4);
			require(table.take(16).data == "BWT5 STREAM FOOT");
		}

		/** @brief Select the parser solely from the image extension. */
		void parse(std::string& data, View ext, std::string name, U64 bytes, Image& image) {
			if (ext == ".mds") {
				mds({data}, bytes, image);
			} else if (ext == ".b5t") {
				b5t({data}, bytes, image);
			} else if (ext == ".bwt") {
				bwt({data}, bytes, image);
			} else {
				const auto upper = [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); };
				std::ranges::transform(data, data.begin(), upper);
				std::ranges::transform(name, name.begin(), upper);
				std::istringstream text(std::move(data));
				if (ext == ".cue") {
					cue(text, name, bytes, image);
				} else {
					ccd(text, bytes, image);
				}
			}
		}

		/** @brief Keep the data stream open between validation and extraction. */
		struct Plan {
			Image image;
			std::ifstream input;

			bool detect(const std::filesystem::path& path) {
				const auto ext = suffix(path);
				auto data = companion(path, ext);
				if (!data) {
					return false;
				}
				input.open(path, std::ios::binary);
				require(input.good());
				parse(*data, ext, path.filename().string(), isocmd_legacy_sector::legacyLength(input), image);
				require(image.validate(input));
				return true;
			}
		};
	} // namespace

	std::optional<std::size_t> estimate(const std::string& path) {
		try {
			Plan plan;
			if (!plan.detect(path)) {
				return {};
			}
			return plan.image.bytes();
		} catch (const Invalid&) {
			return 0;
		}
	}

	std::optional<bool> convert(const std::string& path, const std::string& destination,
		std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled) {
		std::error_code ec;
		bool created = false;
		try {
			if (GlobalState::observeCancellation(cancelled)) {
				return false;
			}
			Plan plan;
			if (!plan.detect(path)) {
				return {};
			}
			if (std::filesystem::equivalent(path, destination, ec) || GlobalState::observeCancellation(cancelled)) {
				return false;
			}
			std::ofstream out(destination, std::ios::binary | std::ios::trunc);
			if (!out) {
				return false;
			}
			created = true;
			const bool ok = plan.image.copy(plan.input, out, completed, cancelled);
			out.close();
			if (ok && out && !GlobalState::observeCancellation(cancelled)) {
				return true;
			}
		} catch (const Invalid&) {
			return false;
		} catch (const std::exception&) {
			// Remove staged output on allocation or stream failure.
		}
		if (created) {
			std::filesystem::remove(destination, ec);
		}
		return false;
	}
} // namespace isocmd_descriptors
