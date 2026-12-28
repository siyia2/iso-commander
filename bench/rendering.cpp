// SPDX-License-Identifier: GPL-3.0-or-later

/** @file rendering.cpp
 * @brief Measure in-memory terminal row clipping and frame assembly.
 */

import std;
import isocmd.frontend.util.terminal.textWidth;

namespace {
	constexpr std::size_t rowCount = 32;
	using Rows = std::array<std::string, rowCount>;

	/** @brief Keep resize widths alongside the frame, as the USB screen does. */
	struct Frame {
		std::string text;
		std::array<std::size_t, rowCount> widths{};
	};

	/** @brief Use the rendering path available in this checkout. */
	void progress(Frame& frame, const Rows& rows, std::size_t columns) {
		frame.text.clear();
		for (std::size_t i = 0; i < rows.size(); ++i) {
#ifdef BENCH_CLIPPED_PREFIX
			const auto line = clippedPrefix(rows[i], columns);
			frame.text += line.text;
			frame.widths[i] = line.width;
#else
			const auto line = clipToWidth(rows[i], columns);
			frame.text += line;
			frame.widths[i] = std::min(visibleWidth(line), columns);
#endif
			frame.text += "\033[0m\n";
		}
	}

	/** @brief Fit rows in a retained page buffer, preserving preceding rows. */
	void list(Frame& frame, const Rows& rows, std::size_t columns) {
		frame.text.clear();
		for (const auto& row : rows) {
			const auto start = frame.text.size();
			frame.text += row;
			fitRowToWidth(frame.text, start, columns);
			frame.text += "\033[0m\n";
		}
	}

	/** @brief Report picoseconds per frame, excluding fixture construction and validation. */
	bool measure(std::string_view key, auto draw, const Rows& rows, std::size_t columns, const Frame& expected) {
		constexpr int iterations = 2000;
		Frame frame;
		frame.text.reserve(expected.text.size() + 2048);
		const auto start = std::chrono::steady_clock::now();
		for (int i = 0; i < iterations; ++i) {
			draw(frame, rows, columns);
			// Make every frame observable under release LTO without timing a checksum.
			asm volatile("" : : "g"(&frame) : "memory");
		}
		const auto elapsed = std::chrono::steady_clock::now() - start;
		if (frame.text != expected.text || frame.widths != expected.widths) {
			std::cerr << "Unexpected frame or row widths for " << key << '\n';
			return false;
		}
		const auto ps = std::chrono::duration_cast<std::chrono::duration<long long, std::pico>>(elapsed);
		std::cout << key << ' ' << ps.count() / iterations << '\n';
		return true;
	}

	/** @brief Clip within the device path at 40 columns and retain all text at 120. */
	bool progressCases() {
		Rows rows;
		Frame narrow, wide;
		for (std::size_t i = 0; i < rows.size(); ++i) {
			const std::string prefix = "\033[32m" + std::string(27, 'x') + "α.iso\033[0m → \033[36m/dev/";
			rows[i] = prefix + "sd" + std::to_string(i % 10) + "\033[0m [===  ] 60% 47.8 MB/s";
			narrow.text += prefix + "\033[0m\n";
			wide.text += rows[i] + "\033[0m\n";
		}
		narrow.widths.fill(40);
		wide.widths.fill(65);
		return measure("render_progress_40", progress, rows, 40, narrow)
			&& measure("render_progress_120", progress, rows, 120, wide);
	}

	/** @brief Force an ellipsis immediately after a multibyte character. */
	bool listCase() {
		Rows rows;
		Frame expected;
		for (std::size_t i = 0; i < rows.size(); ++i) {
			const auto prefix = std::format("\033[33m{:2}. \033[0m", i + 1) + std::string(74, 'a') + "α";
			rows[i] = prefix + std::string(1969, 'z') + ".iso";
			expected.text += prefix + "…\033[0m\n";
		}
		return measure("render_list_long", list, rows, 80, expected);
	}
} // namespace

int main() {
	return progressCases() && listCase() ? 0 : 1;
}
