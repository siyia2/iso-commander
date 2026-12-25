// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

import std;
import isocmd.backend.platform.posix;

namespace isocmd_tests::terminal_diagnostics {
	/** @brief Skip a control sequence through its final byte. */
	inline void skipControlSequence(std::string_view raw, std::size_t& i) {
		while (i < raw.size()) {
			const unsigned char c = raw[i++];
			if (c >= 0x40 && c <= 0x7e) {
				break;
			}
		}
	}

	/** @brief Skip a control string through ST or the OSC bell terminator. */
	inline void skipControlString(std::string_view raw, std::size_t& i, char kind) {
		while (i < raw.size()) {
			if (raw[i++] == '\a' && kind == ']') {
				break;
			}
			if (raw[i - 1] == '\033' && i < raw.size() && raw[i] == '\\') {
				++i;
				break;
			}
		}
	}

	/** @brief Skip a terminal escape sequence without executing it. */
	inline void skipEscape(std::string_view raw, std::size_t& i) {
		if (++i == raw.size()) {
			return;
		}
		const char kind = raw[i++];
		if (kind == '[') {
			skipControlSequence(raw, i);
		} else if (kind == ']' || kind == 'P' || kind == '_' || kind == '^' || kind == 'X') {
			skipControlString(raw, i, kind);
		} else if (kind >= 0x20 && kind <= 0x2f) {
			while (i < raw.size() && raw[i] >= 0x20 && raw[i] <= 0x2f) {
				++i;
			}
			if (i < raw.size()) {
				++i;
			}
		}
	}

	/** @brief Retain the last 30 distinct consecutive nonempty lines. */
	inline void finishPreviewLine(std::deque<std::string>& lines, std::string& line, bool& omitted) {
		if (!line.empty() && (lines.empty() || lines.back() != line)) {
			lines.push_back(std::move(line));
			if (lines.size() > 30) {
				lines.pop_front();
				omitted = true;
			}
		}
		line.clear();
	}

	/** @brief Produce a bounded, inert tail of the capture for failure reporting only. */
	inline std::string preview(std::string_view raw) {
		std::deque<std::string> lines;
		std::string line;
		bool omitted = false;
		for (std::size_t i = 0; i < raw.size();) {
			const unsigned char c = raw[i];
			if (c == 27) {
				skipEscape(raw, i);
				continue;
			}
			++i;
			if (c == '\r' || c == '\n') {
				finishPreviewLine(lines, line, omitted);
			} else if (c == '\t' || (c >= 32 && c != 127)) {
				if (line.size() < 240) {
					line += c == '\t' ? ' ' : static_cast<char>(c);
				} else if (line.size() == 240) {
					line += "...";
				}
			}
		}
		finishPreviewLine(lines, line, omitted);
		std::string result = omitted ? "[earlier lines omitted]\n" : "";
		for (const auto& entry : lines) {
			result += entry + '\n';
		}
		return result;
	}

	/** @brief Persist raw bytes in a private file outside the disposable test sandbox. */
	inline std::string saveCapture(std::string_view raw) {
		std::string path = "/tmp/isocmd-pty-XXXXXX";
		const int fd = posix::mkstemp(path.data());
		if (fd < 0) {
			return {};
		}
		while (!raw.empty()) {
			const auto count = posix::write(fd, raw.data(), raw.size());
			if (count < 0 && posix::error() == posix::kEINTR) {
				continue;
			}
			if (count <= 0) {
				break;
			}
			raw.remove_prefix(static_cast<std::size_t>(count));
		}
		const bool closed = posix::close(fd) == 0;
		return path + (raw.empty() && closed ? "" : " (possibly incomplete)");
	}

	/** @brief Report a failed PTY capture without changing the assertion input. */
	inline void printOutput(std::string_view raw) noexcept {
		try {
			const auto path = saveCapture(raw);
			std::cerr << "PTY capture: " << (path.empty() ? "could not save raw log" : path) << '\n'
				<< "PTY output (last 30 distinct consecutive lines):\n" << preview(raw);
		} catch (...) {
			// Reporting must not replace the original test failure.
		}
	}
} // namespace isocmd_tests::terminal_diagnostics
