// SPDX-License-Identifier: GPL-3.0-or-later

/** @file directoryScan.cppm
 *  @brief Stop on the first traversal error and retain the filesystem diagnostic.
 */
export module isocmd.util.directoryScan;

import std;

export namespace directory_scan {
	namespace fs = std::filesystem;

	/// A vanished entry or dangling link is a nonmatch, as with the throwing status queries.
	inline void clearMissing(std::error_code& ec) {
		if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory)
			ec.clear();
	}

	template<class Iterator>
	class Scan {
		static constexpr bool recursive = std::is_same_v<Iterator, fs::recursive_directory_iterator>;
		std::error_code ec;
		Iterator it;

	public:
		std::optional<fs::filesystem_error> error;

		explicit Scan(const fs::path& root) : it(root, ec) {
			if (ec) error.emplace(recursive ? "recursive directory iterator cannot open directory"
				: "directory iterator cannot open directory", root, ec);
		}

		explicit operator bool() const { return !error && it != Iterator{}; }
		const fs::directory_entry& entry() const { return *it; }

		void advance() {
			if (error) return;
			it.increment(ec);
			if (ec) error.emplace(recursive ? "cannot increment recursive directory iterator"
				: "cannot increment directory iterator", ec);
		}

		bool beyondDepth(int limit) {
			if (limit < 0 || it.depth() <= limit) return false;
			it.disable_recursion_pending();
			return true;
		}

		bool checkType(bool matches, const char* operation) {
			if (ec) {
				clearMissing(ec);
				if (ec) error.emplace(operation, it->path(), ec);
			}
			return matches;
		}

		bool symlink() {
			return checkType(it->is_symlink(ec), "symlink_status");
		}

		bool regularFile() {
			return !error && checkType(it->is_regular_file(ec), "status");
		}

		bool directory() {
			return !error && checkType(it->is_directory(ec), "status");
		}

		fs::file_status linkStatus() {
			const auto result = it->symlink_status(ec);
			if (ec && result.type() != fs::file_type::not_found)
				error.emplace("symlink_status", it->path(), ec);
			return result;
		}

		void insertCanonical(std::unordered_set<std::string>& paths) {
			auto path = fs::canonical(it->path(), ec);
			if (ec) error.emplace("cannot make canonical path", it->path(), ec);
			else paths.insert(path.string());
		}
	};

	using Directory = Scan<fs::directory_iterator>;
	using Tree = Scan<fs::recursive_directory_iterator>;
}
