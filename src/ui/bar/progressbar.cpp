// SPDX-License-Identifier: GPL-3.0-or-later

import std;
import isocmd.platform.posix;
import isocmd.input.lineEditor;
import isocmd.core.cancellation;
import isocmd.core.uiState;
import isocmd.input.inputHandling;
import isocmd.input.terminalControl;
import isocmd.input.promptCompletion;
import isocmd.proc.process;
import isocmd.ui.bar.progressBarSizeWatcher;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.cli.termSize;
import isocmd.ui.display.themes;
import isocmd.ui.display.lineEditorResize;

namespace {

	// ============================================================================
	// Progress-specific line editor resize hook
	// ============================================================================

	/// Repaint callback used by the line editor resize hook while the verbose prompt
	/// waits. editorResizeHook is a plain function pointer and cannot carry state,
	/// so the active callback is reached through this pointer (set only around
	/// that one editLine() call).
	std::function<void()>* g_progressResizeHook = nullptr;

	/// editorResizeHook trampoline: forwards to the active callback, if any.
	void progressResizeHookTrampoline() {

		if (g_progressResizeHook) (*g_progressResizeHook)();

	}

	// ============================================================================
	// Progress-bar terminal input handling
	// ============================================================================

	/// Terminal progress bar with input blocking and themed output.

	posix::termios oldt {};
	int oldf = 0;

	/**
	 * @brief Disables terminal canonical mode and echoing to block user input
	 *        during progress updates.
	 *
	 * @param oldt Pointer to store original terminal settings.
	 * @param oldf Pointer to store original file descriptor flags.
	 */
	void disableInputForProgressBar(posix::termios* oldt, int* oldf) {

		posix::termios newt;

		posix::tcgetattr(posix::kSTDIN_FILENO, oldt);
		newt = *oldt;
		newt.c_lflag &= ~(posix::kICANON | posix::kECHO);
		posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSANOW, &newt);

		*oldf = posix::fcntl(posix::kSTDIN_FILENO, posix::kF_GETFL, 0);
		posix::fcntl(posix::kSTDIN_FILENO, posix::kF_SETFL, *oldf | posix::kO_NONBLOCK);

	}

	/**
	 * @brief Restores terminal settings to their original state.
	 *
	 * @param oldt Pointer to original terminal settings.
	 * @param oldf Original file descriptor flags.
	 */
	void restoreInput(posix::termios* oldt, int oldf) {

		posix::tcsetattr(posix::kSTDIN_FILENO, posix::kTCSANOW, oldt);
		posix::fcntl(posix::kSTDIN_FILENO, posix::kF_SETFL, oldf);

	}

	// ============================================================================
	// Progress-bar formatting and rendering helpers
	// ============================================================================

	constexpr std::size_t kMinBarWidth = 10;
	constexpr int kMinSafeCols = 8;

	bool sameSize(const TermSize& a, const TermSize& b) {

		return a.cols == b.cols && a.rows == b.rows;

	}

	std::size_t numDigits(std::size_t n) {

		std::size_t d = 1;

		while (n >= 10) {
			n /= 10;
			++d;
		}

		return d;

	}

	std::string formatSize(double bytes) {

		std::stringstream ss;

		const char* units[] = {" B", " KB", " MB", " GB"};
		int unit = 0;
		double size = bytes;

		while (size >= 1024 && unit < 3) {
			size /= 1024;
			unit++;
		}

		ss << std::fixed << std::setprecision(2) << size << units[unit];
		return ss.str();

	}

	std::string formatFixed(double value, int precision) {

		std::ostringstream o;
		o << std::fixed << std::setprecision(precision) << value;
		return o.str();

	}

	/**
	 * @brief Finds the end of a CSI escape sequence.
	 *
	 * If s[i] starts a CSI escape sequence, returns the index just past it;
	 * otherwise returns i.
	 */
	std::size_t escapeSequenceEnd(const std::string& s, std::size_t i) {

		if (static_cast<unsigned char>(s[i]) != 0x1B ||
		    i + 1 >= s.size() || s[i + 1] != '[') {
			return i;
		}

		std::size_t j = i + 2;

		while (j < s.size() && !(s[j] >= 0x40 && s[j] <= 0x7E)) {
			++j;
		}

		if (j < s.size()) {
			++j;
		}

		return j;

	}

	/// Returns the byte length of the UTF-8 character starting at s[i].
	std::size_t utf8CharLength(const std::string& s, std::size_t i) {

		std::size_t len = 1;

		while (i + len < s.size() &&
		       (static_cast<unsigned char>(s[i + len]) & 0xC0) == 0x80) {
			++len;
		}

		return len;

	}

	/// Clips one line to maxCols visible columns, keeping ANSI escapes intact.
	std::string clipToWidth(const std::string& s, std::size_t maxCols) {

		std::string out;
		out.reserve(s.size());

		std::size_t w = 0;

		for (std::size_t i = 0; i < s.size();) {
			const std::size_t escEnd = escapeSequenceEnd(s, i);

			if (escEnd != i) {
				out.append(s, i, escEnd - i);
				i = escEnd;
				continue;
			}

			const std::size_t len = utf8CharLength(s, i);

			if (w >= maxCols) {
				break;
			}

			out.append(s, i, len);
			i += len;
			++w;
		}

		return out;

	}

	/// Clips every line of a multi-line text.
	std::string clipText(const std::string& text, std::size_t maxCols) {

		std::string out;
		std::size_t start = 0;

		while (true) {
			const std::size_t nl = text.find('\n', start);

			if (nl == std::string::npos) {
				out += clipToWidth(text.substr(start), maxCols);
				break;
			}

			out += clipToWidth(text.substr(start, nl - start), maxCols);
			out += '\n';
			start = nl + 1;
		}

		return out;

	}

	/// Returns the configured processing bar width for an operation.
	int processingBarWidthFor(const std::string& operation) {

		if (operation.find("mount") != std::string::npos ||
		    operation.find("umount") != std::string::npos) {
			return 46;
		}

		if (operation.find("2iso") != std::string::npos) {
			return 47;
		}

		return 41;

	}

	// ============================================================================
	// Progress-bar session
	// ============================================================================

	/**
	 * @brief State and drawing logic behind displayProgressBarWithSize().
	 *
	 * Construction themes the output, blocks terminal input and starts the size
	 * watcher (in that order); run() renders until the operation completes, then
	 * prints the final report and asks the verbose question.
	 */
	class ProgressBarSession {
	public:
		ProgressBarSession(
		    std::atomic<std::size_t>* completedBytes,
		    std::size_t totalBytes,
		    std::atomic<std::size_t>* completedTasks,
		    std::atomic<std::size_t>* failedTasks,
		    std::size_t totalTasks,
		    std::atomic<bool>* isComplete,
		    bool* verbose,
		    const std::string& operation,
		    const std::string& header,
		    std::atomic<std::size_t>* skippedTasks,
		    std::atomic<std::size_t>* cancelledTasks)
		    : pc_(resolveProgressTheme()),
		      completedBytes_(completedBytes),
		      totalBytes_(totalBytes),
		      completedTasks_(completedTasks),
		      failedTasks_(failedTasks),
		      skippedTasks_(skippedTasks),
		      cancelledTasks_(cancelledTasks),
		      totalTasks_(totalTasks),
		      isComplete_(isComplete),
		      verbose_(verbose),
		      operation_(operation),
		      header_(header),
		      processingBarWidth_(processingBarWidthFor(operation)),
		      bytesTrackingEnabled_(completedBytes != nullptr),
		      totalBytesFormatted_(
		          completedBytes != nullptr
		              ? formatSize(static_cast<double>(totalBytes))
		              : std::string()),
		      curSize_(watcher_.get()),
		      lastSize_(curSize_) {}

		void run() {

			std::cout << "\033[?25l" << std::flush;

			posix::pollfd pfds[2] = {
				{posix::kSTDIN_FILENO, posix::kPOLLIN, 0},
				{watcher_.wakeFd(), posix::kPOLLIN, 0},
			};

			bool finished = false;

			while (!finished) {
				waitForEvents(pfds);
				finished = paintFrame();

				if (finished) {
					finish();
				}
			}

			std::cout << '\n';

		}

	private:
		struct InputBlocker {
			InputBlocker() {

				disableInputForProgressBar(&oldt, &oldf);

			}
		};

		struct Counters {
			std::size_t completed;
			std::size_t failed;
			std::size_t skipped;
			std::size_t bytes;
		};

		struct LineContext {
			std::size_t completedTasks = 0;
			std::string timeStr;
			std::string pctStr;
			std::size_t usableCols = 1;
			int barWidth = 0;
			int progressPos = 0;
			bool useFinalLayout = false;
			bool cancelled = false;
			double elapsed = 0.0;
		};

		// ---- main loop ------------------------------------------------------

		static void drainStdin() {

			editorDiscardPendingInput();

			char ch;

			while (posix::read(posix::kSTDIN_FILENO, &ch, 1) > 0) {
			}

		}

		void waitForEvents(posix::pollfd* pfds) {

			if (posix::poll(pfds, 2, 100) > 0) {
				if (pfds[0].revents & posix::kPOLLIN) {
					drainStdin();
				}

				if (pfds[1].revents & posix::kPOLLIN) {
					watcher_.drainWake();
				}
			}

		}

		/**
		 * @brief Draws one frame, repainting the header after a resize.
		 *
		 * @return true when the operation is complete.
		 */
		bool paintFrame() {

			curSize_ = watcher_.get();

			const bool resized = hasDrawn_ && !sameSize(curSize_, lastSize_);

			std::string frame;

			if (kUseSynchronizedOutput) {
				frame.append(kSyncBegin);
			}

			if (resized) {
				frame += "\033[H\033[2J\033[3J";
				frame += resizeHeaderText();
			}

			captureLiveCounters();
			frame += render(false, false, false);

			lastSize_ = curSize_;
			hasDrawn_ = true;

			const bool done = isComplete_->load(std::memory_order_acquire);

			if (!done && lastRenderedLines_ > 1) {
				frame += "\033[";
				frame += std::to_string(lastRenderedLines_ - 1);
				frame += "A";
			}

			if (kUseSynchronizedOutput) {
				frame.append(kSyncEnd);
			}

			std::cout << frame << std::flush;

			return done;

		}

		std::size_t usableCols() const {

			return curSize_.cols > 1 ? curSize_.cols - 1 : 1;

		}

		std::string resizeHeaderText() const {

			return header_.empty()
			    ? std::string("\n")
			    : clipText(header_, usableCols());

		}

		// ---- rendering ------------------------------------------------------

		Counters readCounters() const {

			return {
				completedTasks_->load(std::memory_order_acquire),
				failedTasks_->load(std::memory_order_acquire),
				skippedTasks_ ? skippedTasks_->load(std::memory_order_acquire) : 0,
				bytesTrackingEnabled_
				    ? completedBytes_->load(std::memory_order_acquire)
				    : 0
			};

		}

		/// Retains the last visible counters once cancellation begins. Check on
		/// both sides of the counter reads to reject updates made during cleanup.
		void captureLiveCounters() {

			if (GlobalState::g_operationCancelled.load(std::memory_order_acquire)) return;
			const Counters next = readCounters();
			if (!GlobalState::g_operationCancelled.load(std::memory_order_acquire)) {
				visibleCounters_ = next;
			}

		}

		double elapsedSeconds() const {

			if (frozenElapsedSeconds_ >= 0.0) {
				return frozenElapsedSeconds_;
			}

			return std::chrono::duration_cast<std::chrono::milliseconds>(
			    std::chrono::high_resolution_clock::now() - startTime_).count() / 1000.0;

		}

		/// Uses the same progress metric for live and interrupted reports.
		double overallProgress(const Counters& c, bool forceFull) const {

			if (forceFull) return 1.0;

			const double tasksProgress = totalTasks_ > 0
			    ? (static_cast<double>(c.completed) + c.failed + c.skipped) / totalTasks_
			    : 0.0;
			const double bytesProgress = bytesTrackingEnabled_ && totalBytes_ > 0
			    ? static_cast<double>(c.bytes) / totalBytes_
			    : 0.0;

			return std::clamp(std::max(tasksProgress, bytesProgress), 0.0, 1.0);

		}

		void updateSpeedCache(std::size_t completedBytesValue, double elapsed) {

			if (!bytesTrackingEnabled_ ||
			    completedBytesValue == lastCompletedBytes_) {
				return;
			}

			cachedCompletedBytesFormatted_ =
			    formatSize(static_cast<double>(completedBytesValue));

			const double speed = elapsed > 0.0
			    ? static_cast<double>(completedBytesValue) / elapsed
			    : 0.0;

			cachedSpeedFormatted_ = formatSize(speed) + "/s";
			lastCompletedBytes_ = completedBytesValue;

		}

		/// Returns the widest bar the bytes/speed lines allow.
		std::size_t bytesLinesMaxBar(std::size_t usable) const {

			const std::size_t sizeWidth =
			    std::max<std::size_t>(totalBytesFormatted_.size(), 10);

			const std::size_t line2Text = 11 + sizeWidth + 1 + sizeWidth;
			const std::size_t line3Text = 7 + 10 + 2 + 6;
			const std::size_t textW = std::max(line2Text, line3Text);

			return usable > 3 + textW ? usable - 3 - textW : 0;

		}

		int barWidthFor(
		    std::size_t timeLen,
		    std::size_t usable,
		    bool useFinalLayout) const {

			const std::size_t taskDigits = numDigits(totalTasks_);
			const std::size_t timeWidth = std::max<std::size_t>(timeLen, 5);

			const std::size_t line1Fixed =
			    1 + 2 + 3 + 3 + taskDigits + 1 + taskDigits + 8 + timeWidth + 1;

			std::size_t maxBar = usable > line1Fixed
			    ? usable - line1Fixed
			    : 0;

			if (bytesTrackingEnabled_) {
				maxBar = std::min(maxBar, bytesLinesMaxBar(usable));
			}

			const std::size_t configuredBar = static_cast<std::size_t>(
			    useFinalLayout ? finalBarWidth_ : processingBarWidth_);

			return static_cast<int>(
			    std::min(configuredBar, std::max(kMinBarWidth, maxBar)));

		}

		std::string buildBarLine(const LineContext& ctx) const {

			std::ostringstream l1;

			l1 << color << "[" << color;

			for (int i = 0; i < ctx.barWidth; ++i) {
				l1 << (
				    i < ctx.progressPos
				        ? "="
				        : (i == ctx.progressPos && !ctx.useFinalLayout ? ">" : " ")
				);

				if (i == ctx.progressPos && !ctx.useFinalLayout) {
					l1 << color;
				}
			}

			l1 << color << "] " << ctx.pctStr
			   << "% (" << ctx.completedTasks << "/" << totalTasks_ << ") Time: "
			   << ctx.timeStr << "s";

			return l1.str();

		}

		static std::string indentedLine(
		    const std::string& text,
		    const LineContext& ctx) {

			std::size_t pad = static_cast<std::size_t>(ctx.barWidth) + 3;

			if (pad + text.size() > ctx.usableCols) {
				pad = ctx.usableCols > text.size()
				    ? ctx.usableCols - text.size()
				    : 0;
			}

			return std::string(pad, ' ') + text;

		}

		std::string buildProcessedLine(const LineContext& ctx) const {

			const std::string processed =
			    "Processed: " +
			    ((ctx.useFinalLayout && !ctx.cancelled && visibleCounters_.skipped == 0)
			        ? totalBytesFormatted_
			        : cachedCompletedBytesFormatted_) +
			    "/" + totalBytesFormatted_;

			return indentedLine(processed, ctx);

		}

		std::string buildSpeedLine(const LineContext& ctx) const {

			std::string speedLine = "Speed: ";

			if (ctx.useFinalLayout && !ctx.cancelled) {
				const std::size_t avgBytes = visibleCounters_.skipped == 0
				    ? totalBytes_ : visibleCounters_.bytes;
				const double avgSpeed = ctx.elapsed > 0.0
				    ? static_cast<double>(avgBytes) / ctx.elapsed
				    : 0.0;

				speedLine += formatSize(avgSpeed) + "/s (avg)";
			} else {
				speedLine += cachedSpeedFormatted_;
			}

			return indentedLine(speedLine, ctx);

		}

		std::string render(
		    bool forceFull,
		    bool useFinalLayout,
		    bool cancelled) {

			const Counters& c = visibleCounters_;
			const double overall = overallProgress(c, forceFull);
			const double elapsed = elapsedSeconds();

			updateSpeedCache(c.bytes, elapsed);

			LineContext ctx;

			ctx.completedTasks = useFinalLayout ? finalCompletedTasks_ : c.completed;
			ctx.elapsed = elapsed;
			ctx.timeStr = formatFixed(elapsed, 1);
			ctx.pctStr = formatFixed(overall * 100.0, 0);
			ctx.usableCols = usableCols();
			ctx.useFinalLayout = useFinalLayout;
			ctx.cancelled = cancelled;
			ctx.barWidth = barWidthFor(
			    ctx.timeStr.size(),
			    ctx.usableCols,
			    useFinalLayout);
			ctx.progressPos = static_cast<int>(ctx.barWidth * overall);

			std::vector<std::string> lines;
			lines.reserve(3);

			lines.push_back(buildBarLine(ctx));

			if (bytesTrackingEnabled_) {
				lines.push_back(buildProcessedLine(ctx));
				lines.push_back(buildSpeedLine(ctx));
			}

			std::string out;

			for (std::size_t i = 0; i < lines.size(); ++i) {
				if (i > 0) {
					out += '\n';
				}

				out += "\r\033[2K";
				out += clipToWidth(lines[i], ctx.usableCols);
			}

			lastRenderedLines_ = static_cast<int>(lines.size());

			return out;

		}

		// ---- completion -----------------------------------------------------

		/**
		 * @brief Re-reads the terminal size.
		 *
		 * @return true if it changed since the last painted frame.
		 */
		bool refreshSizeAtEnd() {

			const TermSize nowSize = watcher_.refresh();

			const bool resizedAtEnd = !sameSize(nowSize, lastSize_);

			curSize_ = nowSize;
			lastSize_ = nowSize;

			return resizedAtEnd;

		}

		void freezeFinalState() {

			frozenElapsedSeconds_ =
			    std::chrono::duration_cast<std::chrono::milliseconds>(
			        std::chrono::high_resolution_clock::now() - startTime_
			    ).count() / 1000.0;

			// Worker results are final; a signal alone does not establish that any
			// work was interrupted. Task-only operations can distinguish cancelled
			// entries from ordinary failures without relying on the last repaint.
			const Counters finalCounters = readCounters();
			finalCompletedTasks_ = finalCounters.completed;
			if (cancelledTasks_) {
				const auto cancelled = cancelledTasks_->load(std::memory_order_acquire);
				finalCancelled_ = cancelled != 0;
				visibleCounters_ = finalCounters;
				visibleCounters_.failed -= std::min(cancelled, finalCounters.failed);
				// CLI mount/umount use a synthetic byte counter (one unit per task).
				if (finalCancelled_ && bytesTrackingEnabled_) {
					visibleCounters_.bytes = visibleCounters_.completed +
					    visibleCounters_.failed + visibleCounters_.skipped;
				}
			} else {
				finalCancelled_ = GlobalState::g_operationCancelled.load(std::memory_order_acquire) &&
				    finalCounters.completed + finalCounters.skipped < totalTasks_;
				// Byte-based operations retain the last live percentage and byte/speed
				// counters during cancellation, but always show the final success count.
				if (!finalCancelled_) visibleCounters_ = finalCounters;
			}

			finalSnapTo100_ = (!finalCancelled_ && visibleCounters_.failed == 0);

		}

		void appendStatusLabel(std::ostream& s) const {

			const bool anyCompleted = visibleCounters_.completed > 0;

			if (finalCancelled_) {
				s << pc_.warning << "INTERRUPTED";
			} else if (visibleCounters_.failed > 0) {
				const bool partial = anyCompleted || visibleCounters_.skipped > 0;
				s << (partial ? pc_.warning : pc_.failure)
				  << (partial ? "PARTIAL" : "FAILED");
			} else if (!anyCompleted && totalTasks_ > 0 && visibleCounters_.skipped == totalTasks_) {
				s << pc_.warning << "SKIPPED";
			} else {
				s << pc_.success << "COMPLETED";
			}

		}

		std::string statusAndBar() {

			std::ostringstream s;

			s << "\r\033[2K" << color << " Status: " << operation_ << color
			  << " → ";

			appendStatusLabel(s);

			s << pc_.reset << '\n';
			s << render(finalSnapTo100_, true, finalCancelled_);

			return s.str();

		}

		void printFinalReport(bool resizedAtEnd) {

			std::ostringstream fin;

			if (kUseSynchronizedOutput) {
				fin << kSyncBegin;
			}

			if (resizedAtEnd) {
				fin << "\033[H\033[2J\033[3J"
				    << resizeHeaderText()
				    << "\033[1A";
			} else {
				fin << "\033[1J\033[" << lastRenderedLines_ << "A";
			}

			fin << statusAndBar();

			if (kUseSynchronizedOutput) {
				fin << kSyncEnd;
			}

			std::cout << fin.str() << std::flush;

		}

		void finish() {

			std::signal(posix::kSIGINT, posix::ignoreSignal());

			const bool resizedAtEnd = refreshSizeAtEnd();

			freezeFinalState();
			printFinalReport(resizedAtEnd);

			std::cout << "\n\n";

			restoreInput(&oldt, oldf);
			reset_custom_keybindingsForSelect();
			// Resetting selection bindings restores Page Up/Down history navigation.
			disableLineEditorForConfirmation();

			askVerbose();

			watcher_.stop();

			restoreLineEditor();

		}

		// ---- verbose prompt -------------------------------------------------

		void askVerbose() {

			if (!GlobalState::isNonInteractive.load()) {
				*verbose_ = promptVerbose();
			} else {
				autoVerbose();
			}

		}

		void autoVerbose() {

			disableInputForProgressBar(&oldt, &oldf);

			std::this_thread::sleep_for(std::chrono::milliseconds(500));

			restoreInput(&oldt, oldf);

			std::cout << "\033[?25h" << std::flush;

			*verbose_ = true;

		}

		std::string makePrompt(std::string_view text) const {

			std::string prompt("\001");
			prompt
			    .append(color)
			    .append("\002")
			    .append(text)
			    .append("\001")
			    .append(pc_.reset)
			    .append("\002");
			return prompt;

		}

		std::string promptFor(int cols) const {

			using namespace std::string_view_literals;

			static constexpr auto fullText = "Display verbose output? (y/n): "sv;
			static constexpr auto shortText = "Verbose? (y/n): "sv;
			static constexpr auto tinyText = "y/n: "sv;

			if (cols >= static_cast<int>(fullText.size()) + 2) {
				return makePrompt(fullText);
			}

			if (cols >= static_cast<int>(shortText.size()) + 2) {
				return makePrompt(shortText);
			}

			return makePrompt(tinyText);

		}

		/// Asks "Display verbose output?" and returns true for y/Y.
		bool promptVerbose() {

			std::cout << "\033[?25h" << std::flush;

			// Keep the dimensions of the final painted report. A resize between
			// that report and the prompt remains pending in the watcher's pipe.
			const std::string res = readAnswerWithResizeHook(lastSize_);

			return res == "y" || res == "Y";

		}

		std::string readAnswerWithResizeHook(const TermSize& startSize) {

			std::string prompt = promptFor(static_cast<int>(startSize.cols));
			std::function<void()> onResize = [&] { onPromptResize(prompt); };

			// Borrow the running watcher's self-pipe rather than installing
			// another signal handler. Suppress unrelated background refreshes,
			// as before, and restore every hook even if editing throws.
			struct ResizeHookGuard {
				EditorHook* savedEvent = editorEventHook;
				EditorRedisplay* savedResize = editorResizeHook;
				int savedWakeFd = editorResizeWakeFd;
				bool savedSafetyCheck = editorResizeSafetyCheck;
				int savedCatch = editorCatchSigwinch;
				std::function<void()>* savedCallback = g_progressResizeHook;

				ResizeHookGuard(std::function<void()>& callback, int fd) {

					g_progressResizeHook = &callback;
					editorEventHook = nullptr;
					editorResizeHook = progressResizeHookTrampoline;
					editorResizeWakeFd = fd;
					editorResizeSafetyCheck = true;
					editorCatchSigwinch = 0;

				}

				~ResizeHookGuard() {

					editorCatchSigwinch = savedCatch;
					editorResizeWakeFd = savedWakeFd;
					editorResizeSafetyCheck = savedSafetyCheck;
					editorResizeHook = savedResize;
					editorEventHook = savedEvent;
					g_progressResizeHook = savedCallback;

				}
			} guard(onResize, watcher_.wakeFd());

			return editLineWithResize(prompt).value_or(std::string{});

		}

		/**
		 * @brief Repaints the frozen final report and prompt when dimensions change.
		 */
		void onPromptResize(std::string& prompt) {

			// A safety check can run without a signal or dirty flag, so always
			// query the actual size. Unchanged dimensions need no repaint.
			const TermSize now = watcher_.refresh();

			if (sameSize(now, lastSize_)) return;

			curSize_ = now;
			lastSize_ = now;

			editorSetScreenSize(
			    static_cast<int>(now.rows),
			    static_cast<int>(now.cols));

			const std::string newPrompt = promptFor(static_cast<int>(now.cols));

			if (newPrompt != prompt) {
				prompt = newPrompt;
				editorSetPrompt(prompt);
			}

			// A report cannot be safely drawn below the minimum width. Keep
			// the input row usable and repaint the report once space returns.
			if (now.cols < kMinSafeCols) {
				editorForcedUpdateDisplay();
				return;
			}

			repaintReportBeforePrompt();

			editorForcedUpdateDisplay();

			if (kUseSynchronizedOutput) {
				std::cout << kSyncEnd << std::flush;
			}

		}

		void repaintReportBeforePrompt() {

			std::string body;

			if (kUseSynchronizedOutput) {
				body.append(kSyncBegin);
			}

			body += "\033[H\033[2J\033[3J";
			body += resizeHeaderText();
			body += "\033[1A";
			body += statusAndBar();
			body += "\n\n";

			std::cout << body << std::flush;

		}

		// ---- data -----------------------------------------------------------

		ProgressBarColors pc_;
		InputBlocker inputBlocker_;

		std::atomic<std::size_t>* completedBytes_;
		std::size_t totalBytes_;

		std::atomic<std::size_t>* completedTasks_;
		std::atomic<std::size_t>* failedTasks_;
		std::atomic<std::size_t>* skippedTasks_;
		std::atomic<std::size_t>* cancelledTasks_;
		std::size_t totalTasks_;

		std::atomic<bool>* isComplete_;
		bool* verbose_;

		const std::string& operation_;
		const std::string& header_;

		int processingBarWidth_;
		int finalBarWidth_ = 30;

		std::chrono::high_resolution_clock::time_point startTime_ =
		    std::chrono::high_resolution_clock::now();

		bool bytesTrackingEnabled_;

		std::string totalBytesFormatted_;

		std::size_t lastCompletedBytes_ = std::numeric_limits<std::size_t>::max();

		std::string cachedCompletedBytesFormatted_ = "0.00 B";
		std::string cachedSpeedFormatted_ = "0.00 B/s";

		ProgressBarSizeWatcher watcher_;

		TermSize curSize_;
		TermSize lastSize_;

		bool hasDrawn_ = false;

		int lastRenderedLines_ = 1;

		double frozenElapsedSeconds_ = -1.0;

		Counters visibleCounters_{};
		std::size_t finalCompletedTasks_ = 0;

		bool finalCancelled_ = false;
		bool finalSnapTo100_ = false;
	};

} // namespace

/**
 * @brief Displays a multi-line progress bar with byte tracking, task counts,
 *        and elapsed time.
 *
 * @par Terminal width
 * The bar width is configured per operation (41 / 46 / 47 columns while
 * running, 30 in the final layout) but is shrunk whenever the terminal
 * is too narrow for the widest line. The fit is computed from worst-case text
 * widths (3-digit percentage, task-count digits, a 5-character time,
 * "1023.99 MB"-style sizes), so the bar width stays stable instead of
 * jittering as the numbers grow. The bar never goes below 10 columns; if the
 * terminal is narrower than that allows, lines are clipped (ANSI-escape and
 * UTF-8 aware) instead of wrapping. The last column is always kept free so a
 * line can never trigger auto-wrap. If the terminal size cannot be determined
 * (stdout is not a tty), 80x24 is assumed; if a later query fails
 * transiently, the last known good size is kept so it is not mistaken for a
 * resize.
 *
 * @par Terminal resize
 * A ProgressBarSizeWatcher installs a SIGWINCH handler (chained to the
 * previously installed one) that writes to a self-pipe polled together with
 * stdin, so a resize is repainted immediately and no polling thread is
 * needed. The loop also still renders every 100 ms for live values. The
 * watcher only reports sizes; all drawing happens on the calling thread.
 * Redrawing relies on moving the cursor up over the previous frame, which
 * cannot be trusted after a resize: the terminal may have reflowed the old
 * lines or pushed them into scrollback, where cursor movement cannot reach.
 * When the size changes, the screen and scrollback are wiped, the
 * caller-supplied @p header ("Processing ... (Ctrl+c:cancel)") is reprinted,
 * and the block is redrawn below it, so the header line that the final
 * "Status:" report overwrites is preserved. The same check runs once more
 * when the operation completes, so a resize between the last frame and the
 * final report is handled.
 *
 * @par Skipped tasks
 * Skips advance task progress without increasing the successful count. The
 * skip count is not displayed in the progress bar. When skips occur, the
 * final byte and speed lines use the recorded byte counter.
 * An all-skipped batch reports SKIPPED; mixed success and skips report COMPLETED.
 * With failures, PARTIAL requires at least one successful or skipped task;
 * otherwise the status is FAILED. Actual cancellation takes priority.
 *
 * @par Cancellation
 * Without a cancelled-task counter, the last visible percentage and byte/speed
 * counters are retained during cancellation. Once workers finish, the displayed
 * successful-task count reflects their actual final count. With a cancelled-task
 * counter, final task progress instead excludes exactly those cancelled entries;
 * a late signal without cancelled entries does not change the final status.
 * Elapsed time still includes cleanup.
 *
 * @par Resize at the verbose prompt
 * The watcher keeps running while the "Display verbose output?" prompt waits.
 * The line editor waits on the watcher's self-pipe alongside stdin and invokes
 * editorResizeHook on notification and periodically to catch missed signals.
 * The hook compares the watcher's size with the last painted one and, on a change,
 * wipes the screen, repaints the final report (header, status, bar, with the
 * elapsed time and counters frozen at completion) and then calls
 * editorRedisplay() so the prompt and any half-typed answer
 * are restored. The whole repaint is one synchronized update. The line editor's own
 * SIGWINCH handling is disabled for that call (editorCatchSigwinch = 0), so the
 * watcher's handler is the only one involved.
 *
 * @par Structure
 * The work is done by ProgressBarSession (anonymous namespace above): a
 * small class whose methods each handle one concern (progress maths, bar
 * layout, line building, final report, verbose prompt). This function only
 * forwards its arguments and runs the session.
 *
 * @param completedBytes Atomic counter for bytes processed.
 * @param totalBytes     Total bytes to process.
 * @param completedTasks Atomic counter for successful tasks.
 * @param failedTasks    Atomic counter for failed tasks.
 * @param skippedTasks   Optional atomic counter for skipped tasks.
 *                       Skips advance progress but not the successful count.
 * @param cancelledTasks Optional subset of failed tasks that were cancelled.
 *                       Enables exact final task-only cancellation accounting.
 * @param isComplete     Atomic boolean signaling operation completion.
 * @param verbose        Pointer to boolean to store user preference for
 *                       verbose output.
 * @param operation      Description of the current operation.
 * @param header         Exact text the caller printed above the progress
 *                       block (blank line, "Processing ... (Ctrl+c:cancel)"
 *                       line, trailing newline). Reprinted after a resize
 *                       wipe. If empty, a single blank line is used instead.
 */
void displayProgressBarWithSize(
    std::atomic<std::size_t>* completedBytes,
    std::size_t totalBytes,
    std::atomic<std::size_t>* completedTasks,
    std::atomic<std::size_t>* failedTasks,
    std::size_t totalTasks,
    std::atomic<bool>* isComplete,
    bool* verbose,
    const std::string& operation,
    const std::string& header,
    std::atomic<std::size_t>* skippedTasks,
    std::atomic<std::size_t>* cancelledTasks) {

	ProgressBarSession session(
	    completedBytes,
	    totalBytes,
	    completedTasks,
	    failedTasks,
	    totalTasks,
	    isComplete,
	    verbose,
	    operation,
	    header, skippedTasks, cancelledTasks);

	session.run();

}

// Keep the std::thread constructor instantiation in a single translation unit.
std::thread launchProgressBar(
    std::atomic<std::size_t>* completedBytes,
    std::size_t totalBytes,
    std::atomic<std::size_t>* completedTasks,
    std::atomic<std::size_t>* failedTasks,
    std::size_t totalTasks,
    std::atomic<bool>* isComplete,
    bool* verbose,
    const std::string& operation,
    const std::string& header,
    std::atomic<std::size_t>* skippedTasks,
    std::atomic<std::size_t>* cancelledTasks) {

	return std::thread(displayProgressBarWithSize,
	                   completedBytes, totalBytes,
	                   completedTasks, failedTasks, totalTasks,
	                   isComplete, verbose, operation, header, skippedTasks, cancelledTasks);

}
