// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file searchProgress.cpp
 * @brief Resize-aware progress display for directory searches.
 */

module isocmd.search.ui.search;

import std;
import isocmd.platform.joiningThread;
import isocmd.util.stringManipulation;
import isocmd.platform.posix;
import isocmd.input.terminalControl;
import isocmd.ui.bar.progressBarResizeWatcher;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.cli.terminalSize;
import isocmd.ui.cli.textWidth;
import isocmd.ui.display.themes;

namespace {

	/**
	 * @brief Rebuilds the prompt after terminal reflow; otherwise updates only the counter.
	 */
	void paintSearchProgress(const std::function<void()>& repaintPrompt,
		TermSize size, std::size_t count, bool rebuild) {

		const std::string text = "Total files processed: " + std::to_string(count);
		const auto line = clipToWidth(text, size.cols ? size.cols - 1 : text.size());
		// Disable autowrap for the counter itself: the terminal may shrink
		// again between measuring its width and consuming this frame.
		std::string frame = "\r\033[2K\033[?7l";
		appendText(frame, {color, line, "\033[?7h"});

		SyncOutput sync;
		if (rebuild) {
			clearScrollBuffer();
			repaintPrompt();
			std::cout << '\n';
		}
		std::cout << frame;

	}

	/**
	 * @brief Notices resize bursts even when the final dimensions are unchanged.
	 */
	bool consumeSearchResize(ProgressBarResizeWatcher& watcher) {

		if (watcher.wakeFd() < 0) return false;
		posix::pollfd fd{watcher.wakeFd(), posix::kPOLLIN, 0};
		if (posix::poll(&fd, 1, 0) <= 0 || !(fd.revents & posix::kPOLLIN)) return false;
		watcher.drainWake();
		return true;

	}

} // namespace

/**
 * @brief Run discovery while updating the terminal progress display and handling resize events.
 */
std::error_code runSearchWithProgress(const std::function<void()>& operation,
	const std::atomic<std::size_t>& totalFiles,
	const std::function<void()>& repaintPrompt) {

	ProgressBarResizeWatcher watcher;
	TermSize lastSize = watcher.refresh();
	auto lastCount = totalFiles.load(std::memory_order_relaxed);
	paintSearchProgress(repaintPrompt, lastSize, lastCount, true);

	// The coordinator waits for the existing traversal pool; only this
	// calling UI thread renders. Join before releasing the task and its captures.
	std::packaged_task<void()> task(std::cref(operation));
	auto pending = task.get_future();
	posix::JoiningThread coordinator;
	if (const int error = coordinator.start([&task] { task(); }))
		return {error, std::generic_category()};
	constexpr auto interval = std::chrono::milliseconds(16);
	while (pending.wait_for(interval) != std::future_status::ready) {
		const bool notified = consumeSearchResize(watcher);
		const auto size = watcher.refresh();
		const auto count = totalFiles.load(std::memory_order_relaxed);
		const bool resized = notified || size != lastSize;
		if (resized || count != lastCount) {
			paintSearchProgress(repaintPrompt, size, count, resized);
			lastSize = size;
			lastCount = count;
		}
	}
	coordinator.join();
	pending.get();
	// Always rebuild the last frame: a resize can race with completion.
	paintSearchProgress(repaintPrompt, watcher.refresh(), totalFiles.load(), true);
	return {};

}
