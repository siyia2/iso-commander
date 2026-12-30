// SPDX-License-Identifier: GPL-3.0-or-later

/** @file descriptors.cpp
 * @brief Parse track positions and bind regular sibling data files.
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

		using Path = std::filesystem::path;

		std::string lower(std::string value) {
			for (auto& ch : value) {
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			}
			return value;
		}

		/** @brief Decode bounded UTF-16LE filenames, rejecting malformed surrogate pairs. */
		std::string filename(View raw, bool wide) {
			if (!wide) {
				return std::string(raw.substr(0, raw.find('\0')));
			}
			Table text{raw};
			std::u16string name;
			while (text.pos < raw.size()) {
				const auto ch = text.next(2);
				if (!ch) {
					break;
				}
				require(name.size() < 255);
				name += static_cast<char16_t>(ch);
			}
			try {
				return Path(name).string();
			} catch (const std::filesystem::filesystem_error&) {
				throw Invalid{};
			}
		}

		/** @brief A physical member stays pinned through validation and extraction. */
		struct Member {
			int fd = -1;
			posix::Stat info{};
			~Member() {
				if (fd >= 0) {
					posix::close(fd);
				}
			}
		};

		struct Range {
			U64 base, size;
		};

		/** @brief Provide absolute seeks and bounded reads across consecutive physical files. */
		class Parts : public std::streambuf {
			struct Piece {
				int fd;
				U64 begin, end, offset;
			};
			std::map<Path, Member> opened;
			std::vector<Piece> pieces;
			U64 cursor = 0;

			pos_type seekpos(pos_type pos, std::ios::openmode mode) override {
				return seekoff(off_type(pos), std::ios::beg, mode);
			}

			pos_type seekoff(off_type pos, std::ios::seekdir dir, std::ios::openmode) override {
				if (dir != std::ios::beg || pos < 0 || U64(pos) > bytes) {
					return pos_type(-1);
				}
				cursor = pos;
				return pos_type(pos);
			}

			std::streamsize xsgetn(char* dst, std::streamsize count) override {
				auto it = std::ranges::upper_bound(pieces, cursor, {}, &Piece::end);
				std::streamsize done = 0;
				while (done < count && it != pieces.end()) {
					const auto length = std::min<U64>(count - done, it->end - cursor);
					const auto n = posix::pread(it->fd, dst + done, length, it->offset + cursor - it->begin);
					if (n < 0 && posix::error() == posix::kEINTR) {
						continue;
					}
					if (n <= 0) {
						break;
					}
					cursor += n;
					done += n;
					if (cursor == it->end) {
						++it;
					}
				}
				return done;
			}

			Member& openMember(const Path& path) {
				auto [it, fresh] = opened.try_emplace(path);
				auto& member = it->second;
				if (fresh) {
					require(opened.size() <= 99);
					posix::Stat before{};
					require(!posix::lstat(path.c_str(), &before) && posix::isRegular(before.st_mode));
					member.fd = posix::open(path.c_str(), posix::kO_RDONLY | posix::kO_CLOEXEC |
						posix::kO_NOFOLLOW | posix::kO_NONBLOCK);
					auto& st = member.info;
					require(member.fd >= 0 && !posix::fstat(member.fd, &st) &&
						posix::isRegular(st.st_mode) && st.st_size > 0);
					require(st.st_dev == before.st_dev && st.st_ino == before.st_ino);
					for (const auto& [other, file] : opened) {
						require(other == path || st.st_dev != file.info.st_dev || st.st_ino != file.info.st_ino);
					}
				}
				return member;
			}

			static bool numberedExtension(View ext, View kind) {
				return ext.size() == 4 && ext[3] >= '0' && ext[3] <= '9' &&
					((kind == ".mdf" && ext.starts_with(".md")) ||
					(kind == ".b5i" && ext.starts_with(".b5")) || (kind == ".bwi" && ext.starts_with(".bw")));
			}

		public:
			Path primary;
			U64 bytes = 0;
			std::set<Path> names;

			/** @brief Resolve only sibling data files of the expected image family. */
			Path resolve(std::string name) const {
				if (name.empty()) {
					return primary;
				}
				require(name.size() <= 255 && name.find_first_of("/\\:") == name.npos && !name.contains('\0'));
				const bool wildcard = name.starts_with("*.") && name.size() == 5;
				if (name.starts_with("*.")) {
					name.replace(0, 1, primary.stem().string());
				}
				const auto ext = lower(Path(name).extension().string());
				const auto kind = lower(primary.extension().string());
				require(ext == kind || numberedExtension(ext, kind));
				// Only wildcard references inherit the selected image's extension case.
				return wildcard && ext == kind ? primary : primary.parent_path() / name;
			}

			/** @brief Append one file or a declared byte range to the logical input stream. */
			Range append(const Path& path, U64 offset = 0, U64 size = 0) {
				names.insert(path);
				auto& member = openMember(path);
				const auto length = U64(member.info.st_size);
				require(offset < length && size <= length - offset && pieces.size() < 400);
				if (!size) {
					size = length - offset;
				}
				require(size <= (U64(1) << 32));
				const auto start = bytes;
				bytes += size;
				pieces.push_back({member.fd, start, bytes, offset});
				return {start, size};
			}

			bool aliases(const Path& destination) const {
				posix::Stat st{};
				if (posix::stat(destination.c_str(), &st)) {
					return posix::error() != posix::kENOENT;
				}
				return std::ranges::any_of(opened, [&](const auto& entry) {
					const auto& info = entry.second.info;
					return info.st_dev == st.st_dev && info.st_ino == st.st_ino;
				});
			}
		};

		/** @brief Physical sector indexes, plus optional absolute addresses from CloneCD. */
		struct Index {
			unsigned mode = 0, stride = 2352, gap = 0, post = 0;
			std::optional<unsigned> zero, one, address;
		};

		/** @brief INDEX 00 occupies the file. PREGAP and POSTGAP occupy only logical addresses. */
		U64 indexed(const std::vector<Index>& tracks, Range file, Image& image, U64 nextLba = 0) {
			const auto bytes = file.size;
			require(!tracks.empty() && tracks.front().one.has_value());
			U64 physical = 0, added = file.base ? nextLba + tracks.front().gap : 0;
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
				const auto lba = t.address ? U64(*t.address) : *t.one + added - (file.base ? 0 : *tracks.front().one);
				require(image.add(file.base + base, end - *t.one, lba, t.stride, t.mode, file.base + bytes));
				physical += (end - begin) * t.stride;
				nextLba = lba + end - *t.one + t.post;
			}
			return nextLba;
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
			if (key == "pregap") {
				require(!t.one && !t.gap);
				t.gap = frames(value);
			} else if (key == "postgap") {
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

		/** @brief Read a literal, optionally quoted CUE filename without stream manipulators. */
		std::string cueFilename(std::istream& line) {
			char first;
			require(bool(line >> first));
			std::string name;
			if (first == '"') {
				require(bool(std::getline(line, name, '"')) && !line.eof());
			} else {
				require(bool(line.putback(first) >> name));
			}
			return name;
		}

		/** @brief Exclude a final CloneCD marker from a single raw data track and its estimate. */
		void trimCueMarker(Parts& parts, const Index& track, Range& range) {
			if (!track.mode || track.stride != 2352 || range.size < 2352 || range.size % 2352) {
				return;
			}
			std::istream input(&parts);
			char mode;
			require(bool(input.seekg(static_cast<std::streamoff>(range.size - 2352 + 15)).read(&mode, 1)));
			if (static_cast<unsigned char>(mode) == 0xe2) {
				range.size -= 2352;
			}
		}

		/** @brief Keep each FILE's local indexes separate from the disc track sequence. */
		struct CueFile {
			Path path;
			std::vector<Index> tracks;
		};

		std::vector<CueFile> cueFiles(std::istream& text, Parts& parts) {
			std::vector<CueFile> files;
			unsigned seq = 0;
			for (std::string row; std::getline(text, row);) {
				std::istringstream line(row);
				std::string key, value, type;
				require(!row.contains('\0'));
				line >> key;
				key = lower(key);
				if (key == "file") {
					require(files.size() < 99);
					value = cueFilename(line);
					require(bool(line >> type));
					require(!value.empty() && lower(type) == "binary");
					require(!value.contains('*'));
					const auto path = parts.resolve(value);
					require(parts.names.insert(path).second);
					files.push_back({path, {}});
				} else if (key == "track") {
					require(!files.empty() && seq < 99 && bool(line >> value >> type));
					require(number(value) == ++seq);
					std::ranges::transform(type, type.begin(), [](unsigned char ch) { return std::toupper(ch); });
					files.back().tracks.push_back(cueType(type));
				} else if (key == "index" || key == "pregap" || key == "postgap") {
					require(!files.empty() && !files.back().tracks.empty());
					cueIndex(files.back().tracks.back(), key, line);
				}
			}
			return files;
		}

		/** @brief Build the track map and identify single tracks eligible for flat session probing. */
		bool cue(const std::vector<CueFile>& files, Parts& parts, Image& image) {
			const bool single = files.size() == 1 && files.front().tracks.size() == 1;
			U64 next = 0;
			for (const auto& file : files) {
				auto range = parts.append(file.path);
				if (single) {
					trimCueMarker(parts, file.tracks.front(), range);
				}
				next = indexed(file.tracks, range, image, next);
			}
			return single;
		}

		/** @brief A CloneCD track table addresses a continuous IMG, optionally split as .001, .002 ... */
		void cloneParts(Parts& parts) {
			posix::Stat st{};
			if (!posix::lstat(parts.primary.c_str(), &st)) {
				parts.append(parts.primary);
			} else {
				require(posix::error() == posix::kENOENT);
			}
			// A missing suffix ends the stream only if no later supported chunk exists.
			bool gap = false, incomplete = false;
			for (unsigned n = 1; n <= 100; ++n) {
				const Path path = parts.primary.string() + "." + std::to_string(1000 + n).substr(1);
				if (posix::lstat(path.c_str(), &st)) {
					require(posix::error() == posix::kENOENT);
					gap = true;
					continue;
				}
				if (gap) {
					parts.names.insert(path);
					incomplete = true;
				} else {
					parts.append(path);
				}
			}
			require(!incomplete && parts.bytes != 0);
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
		std::vector<Index> ccdTracks(std::istream& text, unsigned& leadout) {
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
				} else if (row.starts_with("PLBA=") && point == 0xa2) {
					leadout = std::max(leadout, number(View(row).substr(5)));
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
			return tracks;
		}

		/** @brief One CloneCD TOC record, independent of the order of its fields. */
		struct CcdEntry {
			std::optional<unsigned> session, point, control, lba;

			void field(View row) {
				const auto equal = row.find('=');
				if (equal == View::npos) {
					return;
				}
				const auto key = row.substr(0, equal);
				auto* value = key == "SESSION" ? &session : key == "POINT" ? &point :
					key == "CONTROL" ? &control : key == "PLBA" ? &lba : nullptr;
				if (value) {
					require(!*value);
					const auto field = row.substr(equal + 1);
					// Non-track TOC points can carry negative PLBA values.
					*value = key == "PLBA" && field.starts_with("-") ? 450001u + number(field.substr(1)) : number(field);
				}
			}
		};

		/** @brief Index 01 through the next track or the session lead-out. */
		struct CcdSpan {
			unsigned start, end, control;
		};

		struct CcdToc {
			std::map<unsigned, CcdEntry> tracks;
			std::map<unsigned, unsigned> leadouts;

			void record(const CcdEntry& entry) {
				require(entry.point && entry.session && *entry.session && *entry.session <= 99);
				const auto point = *entry.point;
				if (point == 0xa2) {
					require(entry.lba && *entry.lba <= 450000 && leadouts.emplace(*entry.session, *entry.lba).second);
				} else if (point && point < 100) {
					require(entry.control && *entry.control <= 15 && entry.lba && *entry.lba <= 450000);
					require(tracks.emplace(point, entry).second);
				}
			}

			/** @brief Bound each track by the recorded session rather than the next session's start. */
			std::vector<CcdSpan> spans() const {
				require(!tracks.empty() && !leadouts.empty());
				std::vector<CcdSpan> result;
				unsigned expected = 1, session = 1, previousEnd = 0;
				for (auto it = tracks.begin(); it != tracks.end(); ++it) {
					const auto& [point, entry] = *it;
					require(point == expected++ && *entry.session == session && *entry.lba >= previousEnd);
					const auto lead = leadouts.find(session);
					require(lead != leadouts.end());
					const auto next = std::next(it);
					const bool same = next != tracks.end() && next->second.session == entry.session;
					const auto end = same ? *next->second.lba : lead->second;
					require(end > *entry.lba && end <= lead->second);
					result.push_back({*entry.lba, end, *entry.control});
					previousEnd = end;
					if (!same) {
						++session;
					}
				}
				require(session - 1 == leadouts.size());
				return result;
			}
		};

		/** @brief Read TOC-only descriptors (such as Aaru's CloneCD version 2 output). */
		CcdToc ccdToc(std::istream& text) {
			CcdToc toc;
			std::optional<CcdEntry> entry;
			for (std::string row; std::getline(text, row);) {
				std::erase_if(row, [](unsigned char ch) { return std::isspace(ch); });
				if (row.starts_with("[")) {
					if (entry) {
						toc.record(*entry);
					}
					entry.reset();
					if (row.starts_with("[ENTRY")) {
						entry.emplace();
					}
				} else if (entry) {
					entry->field(row);
				} else if (row.starts_with("DATATRACKSSCRAMBLED=")) {
					require(row == "DATATRACKSSCRAMBLED=0");
				}
			}
			if (entry) {
				toc.record(*entry);
			}
			return toc;
		}

		/** @brief The TOC distinguishes audio from data; the data header identifies its raw mode. */
		unsigned ccdMode(std::istream& input, U64 offset, unsigned control) {
			if (!(control & 4)) {
				return 0;
			}
			std::array<char, 16> header{};
			require(bool(input.seekg(static_cast<std::streamoff>(offset)) && input.read(header.data(), header.size())));
			require(View(header.data(), 12) == isocmd_legacy_sector::legacySync && (header[15] == 1 || header[15] == 2));
			return static_cast<unsigned>(header[15]);
		}

		/** @brief Accept packed sessions or a continuous IMG when the TOC proves its exact size. */
		void ccdTocTracks(std::istream& text, std::istream& input, U64 bytes, Image& image) {
			const auto spans = ccdToc(text).spans();
			constexpr U64 stride = 2352;
			U64 packedSize = 0;
			for (const auto& span : spans) {
				packedSize += span.end - span.start;
			}
			const auto sectors = bytes / stride;
			const auto first = spans.front().start;
			const auto end = spans.back().end;
			require(bytes % stride == 0 && (sectors == packedSize || sectors == end || sectors == end - first));
			const bool packed = sectors == packedSize;
			const auto origin = sectors == end ? 0u : first;
			U64 physical = 0;
			for (const auto& span : spans) {
				const auto count = span.end - span.start;
				const auto base = (packed ? physical : span.start - origin) * stride;
				const auto mode = ccdMode(input, base, span.control);
				require(image.add(base, count, span.start, stride, mode, bytes));
				physical += count;
			}
		}

		/** @brief Prefer explicit CloneCD indexes; otherwise derive tracks from TOC entries. */
		void ccd(std::istream& text, std::istream& input, U64 bytes, Image& image) {
			unsigned leadout = 0;
			const auto tracks = ccdTracks(text, leadout);
			if (!tracks.empty()) {
				// Explicit indexes alone cannot detect a missing final chunk.
				require(indexed(tracks, {0, bytes}, image) >= leadout);
			} else {
				text.clear();
				text.seekg(0);
				ccdTocTracks(text, input, bytes, image);
			}
		}

		/** @brief Resolve Alcohol footer lists once, including tracks that share the same files. */
		struct Alcohol {
			Parts& parts;
			std::map<std::vector<Path>, Range> groups;

			Range files(Table table, Table record) {
				const auto count = record.at(48), footer = record.at(52);
				require(count && count <= 99 && (footer || count == 1));
				std::vector<Path> paths;
				for (unsigned i = 0; i < count; ++i) {
					auto path = parts.primary;
					if (footer) {
						const Table entry{table.slice(footer + i * 16, 16)};
						const auto pos = entry.at(0), wide = entry.at(4, 1);
						require(pos && wide <= 1 && pos < table.data.size());
						const auto name = filename(table.data.substr(pos, 514), wide);
						require(!name.empty() && name.size() <= 255);
						path = parts.resolve(name);
					}
					require(std::ranges::find(paths, path) == paths.end());
					paths.push_back(path);
					parts.names.insert(path);
				}
				if (const auto it = groups.find(paths); it != groups.end()) {
					return it->second;
				}
				const auto begin = parts.bytes;
				for (const auto& path : paths) {
					parts.append(path);
				}
				return groups.emplace(paths, Range{begin, parts.bytes - begin}).first->second;
			}
		};

		/** @brief Alcohol CD tracks have separate physical offsets and index lengths. */
		void mdsTrack(Table table, Table record, Alcohol& disc, Image& image) {
			const auto code = record.at(0, 1) & 15;
			require(code >= 9 && code <= 12);
			const auto extra = record.at(12);
			require(extra >= 88);
			const auto count = table.at(extra + 4);
			const auto mode = code == 9 ? 0u : code == 10 ? 1u : 2u;
			const auto file = disc.files(table, record);
			const auto offset = record.at(40, 8);
			require(offset <= file.size);
			require(image.add(file.base + offset, count, record.at(36), record.at(16, 2), mode, file.base + file.size));
		}

		void mds(Table table, Parts& parts, Image& image) {
			Alcohol disc{parts, {}};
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
					mdsTrack(table, track, disc, image);
				}
				require(session.at(14, 2) == number - 1);
			}
		}

		/** @brief BlindWrite 4 stores length-prefixed strings around each fixed track record. */
		void bwt(Table table, Parts& parts, Image& image) {
			std::map<Path, Range> ranges;
			require(table.take(19).data == "BLINDWRITE TOC FILE");
			table.take(12);
			for (unsigned i = 0; i < 3; ++i) {
				table.skipString();
			}
			const auto count = table.next();
			require(count && count <= 400);
			const auto main = filename(table.take(table.next()).data, false);
			table.skipString();
			table.take(4);
			table.take(table.next(1));
			unsigned number = 1;
			for (unsigned i = 0; i < count; ++i) {
				const auto name = filename(table.take(table.next()).data, false);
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
				const auto path = parts.resolve(name.empty() ? main : name);
				auto [it, fresh] = ranges.try_emplace(path);
				if (fresh) {
					it->second = parts.append(path);
				}
				const auto file = it->second;
				require(image.add(file.base + offset, end - start, start, 2352, t.at(17, 1), file.base + file.size));
			}
		}

		struct Extent {
			std::int64_t start;
			U64 count, stride, base;
		};

		/** @brief Build a continuous byte range even when a track crosses file boundaries. */
		std::vector<Extent> extents(Table& table, Parts& parts) {
			const auto count = table.next();
			require(count && count <= 99);
			table.skipString();
			std::vector<Extent> files;
			for (unsigned i = 0; i < count; ++i) {
				const auto file = table.take(52);
				require(file.at(48) <= 512);
				const auto sectors = file.at(44), length = file.at(4);
				require(sectors && length && length % sectors == 0);
				const auto name = filename(table.take(file.at(48)).data, true);
				table.take(4);
				const auto path = parts.resolve(name);
				const auto range = parts.append(path, file.at(24), length);
				const auto start = static_cast<std::int32_t>(file.at(40));
				if (!files.empty()) {
					require(start >= files.back().start + std::int64_t(files.back().count));
				}
				files.push_back({start, sectors, length / sectors, range.base});
			}
			return files;
		}

		/** @brief Require gapless, equal-width coverage of the entire stored track. */
		void b5Track(Table t, const std::vector<Extent>& files, U64 bytes, Image& image) {
			const auto type = t.at(0, 1);
			const auto gap = t.at(22), sectors = t.at(46);
			const auto start = static_cast<std::int32_t>(t.at(42)) + static_cast<std::int64_t>(gap);
			require(type <= 4 && start >= 0 && gap < sectors);
			auto it = std::ranges::upper_bound(files, start, {}, &Extent::start);
			require(it != files.begin());
			const auto& first = *--it;
			const auto index = U64(start - first.start);
			require(index < first.count);
			auto available = first.count - index;
			while (available < sectors - gap) {
				++it;
				require(it != files.end() && it->stride == first.stride && it->start == start + std::int64_t(available));
				available += it->count;
			}
			const auto mode = type == 1 ? 0u : type == 2 ? 1u : 2u;
			require(image.add(first.base + index * first.stride, sectors - gap, start, first.stride, mode, bytes));
		}

		void b5Session(Table& table, const std::vector<Extent>& files, unsigned seq, U64 bytes, Image& image) {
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
				b5Track(track, files, bytes, image);
			}
			require(session.at(14, 2) + 1 == point);
		}

		void b5t(Table table, Parts& parts, Image& image) {
			const auto header = table.take(260);
			require(header.slice(0, 16) == "BWT5 STREAM SIGN");
			const auto sessions = header.at(50, 2);
			require(sessions && sessions <= 99 && !header.at(120) && !header.at(124));
			table.take(header.at(240) + header.at(244) + header.at(104));
			for (unsigned i = 96; i < 104; i += 2) {
				table.take(header.at(i, 2));
			}
			const auto files = extents(table, parts);
			for (unsigned i = 1; i <= sessions; ++i) {
				b5Session(table, files, i, parts.bytes, image);
			}
			table.take(header.at(256) + 4);
			require(table.take(16).data == "BWT5 STREAM FOOT");
		}

		/** @brief Resolve either a selected descriptor or the companion of a selected image. */
		struct Plan {
			Image image;
			Parts parts;
			std::istream input{&parts};
			bool singleCue = false;

			bool parse(std::string data, View ext, bool explicitTable) {
				if (ext == ".mds") {
					mds({data}, parts, image);
				} else if (ext == ".b5t") {
					b5t({data}, parts, image);
				} else if (ext == ".bwt") {
					bwt({data}, parts, image);
				} else if (ext == ".cue") {
					std::istringstream text(std::move(data));
					const auto files = cueFiles(text, parts);
					require(!files.empty());
					// A CUE may share a stem with an independent BIN in the same directory.
					if (!explicitTable && !parts.names.contains(parts.primary)) {
						return false;
					}
					singleCue = cue(files, parts, image);
				} else {
					cloneParts(parts);
					std::ranges::transform(data, data.begin(), [](unsigned char ch) { return std::toupper(ch); });
					std::istringstream text(std::move(data));
					ccd(text, input, parts.bytes, image);
				}
				return true;
			}

			bool detect(const Path& path, bool discovery = false) {
				auto ext = suffix(path);
				parts.primary = path;
				const auto extension = lower(path.extension().string());
				const auto key = extension.empty() ? View{} : imageKey(View(extension).substr(1));
				if (!key.empty()) {
					ext = extension;
					parts.primary.replace_extension(key);
					posix::Stat st{};
					if (posix::lstat(parts.primary.c_str(), &st) && posix::error() == posix::kENOENT) {
						std::string upper(key);
						std::ranges::transform(upper, upper.begin(), [](unsigned char ch) { return std::toupper(ch); });
						auto alt = path;
						alt.replace_extension(upper);
						if (!posix::lstat(alt.c_str(), &st)) {
							parts.primary = alt;
						}
					}
				}
				auto data = companion(path, ext);
				if (!key.empty()) {
					auto selected = loadTable(path);
					require(selected && (!data || *data == *selected));
					data = std::move(selected);
				}
				if (!data) {
					require(key.empty());
					return false;
				}
				if (!parse(std::move(*data), ext, !key.empty())) {
					return false;
				}
				require(!key.empty() || parts.names.contains(path));
				require(discovery || image.validate(input));
				return true;
			}
		};

		/** @brief Write a validated plan, leaving cleanup to the caller on failure. */
		bool writePlan(Plan& plan, const std::string& destination,
			std::atomic<std::size_t>* completed, std::atomic<bool>* cancelled, bool& created) {
			auto mode = std::ios::out | std::ios::binary | std::ios::trunc;
			if (plan.singleCue) {
				mode |= std::ios::in;
			}
			std::fstream out(destination, mode);
			if (!out) {
				return false;
			}
			created = true;
			// A single CUE track can contain multiple address-preserving sessions.
			const bool ok = plan.image.copy(plan.input, out, completed, cancelled) &&
				(!plan.singleCue || Image::finishFlat(out, cancelled));
			out.close();
			return ok && out && !GlobalState::observeCancellation(cancelled);
		}

	} // namespace

	/** @brief Report members even when a later part is missing, to avoid converting fragments. */
	std::vector<std::string> members(const std::string& path) {
		Plan plan;
		try {
			plan.detect(path, true);
		} catch (const Invalid&) {
			// Only paths already bound by a recognized table can claim data files.
		}
		std::vector<std::string> names;
		for (const auto& member : plan.parts.names) {
			names.push_back(member.string());
		}
		return names;
	}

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
			if (plan.parts.aliases(destination) || std::filesystem::equivalent(path, destination, ec) ||
				GlobalState::observeCancellation(cancelled)) {
				return false;
			}
			if (writePlan(plan, destination, completed, cancelled, created)) {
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
