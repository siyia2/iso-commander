// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file progressBar.cpp
 * @brief Operation progress rendering and completion summaries.
 */

module isocmd.ui.bar.progressBar;

import std;
import isocmd.util.scopeGuards;
import isocmd.util.stringManipulation;
import isocmd.ops.shared.operationResults;
import isocmd.platform.posix;
import isocmd.input.lineEditor.lineEditor;
import isocmd.core.cancellation;
import isocmd.app.execMode;
import isocmd.input.lineEditor.inputHandling;
import isocmd.input.terminalControl;
import isocmd.input.lineEditor.promptCompletion;
import isocmd.ui.bar.progressBarResizeWatcher;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.cli.termSize;
import isocmd.ui.cli.textWidth;
import isocmd.ui.display.themes;
import isocmd.ui.display.lineEditorResize;

namespace {

	// ============================================================================
	// Progress-specific line editor resize hook
	// ============================================================================

	/**
	 * @brief Repaint callback used by the line editor resize hook while the verbose prompt
	 * waits. editorResizeHook is a plain function pointer and cannot carry state,
	 * so the active callback is reached through this pointer (set only around
	 * that one editLine() call).
	 */
	std::function<void()>* g_progressResizeHook = nullptr;

	/**
	 * @brief editorResizeHook trampoline: forwards to the active callback, if any.
	 */
	void progressResizeHookTrampoline() {

		if (g_progressResizeHook) (*g_progressResizeHook)();

	}

	// ============================================================================
	// Progress-bar terminal input handling
	// ============================================================================

	/**
	 * @brief Terminal progress bar with input blocking and themed output.
	 */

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

	/**
	 * @brief Compare terminal row and column counts.
	 */
	bool sameSize(const TermSize& a, const TermSize& b) {

		return a.cols == b.cols && a.rows == b.rows;

	}

	/**
	 * @brief Count the decimal digits needed to display the value.
	 */
	std::size_t numDigits(std::size_t n) {

		std::size_t d = 1;

		while (n >= 10) {
			n /= 10;
			++d;
		}

		return d;

	}

	/**
	 * @brief Format a byte count in the progress display's size units.
	 */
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

	/**
	 * @brief Render a decimal value with the requested precision.
	 */
	std::string formatFixed(double value, int precision) {

		std::ostringstream o;
		o << std::fixed << std::setprecision(precision) << value;
		return o.str();

	}

	/**
	 * @brief Clips every line of a multi-line text.
	 */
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

	/**
	 * @brief Returns the configured processing bar width for an operation.
	 */
	int processingBarWidthFor(const std::string& operation) {

		if (operation.find("mount") != std::string::npos ||
			operation.find("umount") != std::string::npos) {
			return 46;
		}

		if (operation.find("2iso") != std::string::npos) return 47;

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
		/**
		 * @brief Bind the batch counters and initialize terminal state for progress reporting.
		 */
		explicit ProgressBarSession(const ProgressBarContext& context)
			: pc_(resolveProgressTheme()), job_(context),
			  processingBarWidth_(processingBarWidthFor(context.operation)),
			  bytesTrackingEnabled_(context.completedBytes != nullptr),
			  totalBytesFormatted_(
		          context.completedBytes != nullptr
		              ? formatSize(static_cast<double>(context.totalBytes))
		              : std::string()),
			  curSize_(watcher_.get()),
			  lastSize_(curSize_) {}

		/**
		 * @brief Render the batch until completion, then display its final status.
		 */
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
			/**
			 * @brief Save the terminal settings and suppress input during progress rendering.
			 */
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

		/**
		 * @brief Drop buffered editor input and pending terminal bytes while the operation runs.
		 */
		static void drainStdin() {

			editorDiscardPendingInput();

			char ch;

			while (posix::read(posix::kSTDIN_FILENO, &ch, 1) > 0) {
			}

		}

		/**
		 * @brief Wait for input, a resize notification or the next progress update.
		 */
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


			if (resized) {
				frame += "\033[H\033[2J\033[3J";
				frame += resizeHeaderText();
			}

			captureLiveCounters();
			frame += render(false, false, false);

			lastSize_ = curSize_;
			hasDrawn_ = true;

			const bool done = job_.isComplete->load(std::memory_order_acquire);

			if (!done && lastRenderedLines_ > 1) {
				frame += "\033[";
				frame += std::to_string(lastRenderedLines_ - 1);
				frame += "A";
			}

			SyncOutput sync;
			std::cout << frame << std::flush;

			return done;

		}

		/**
		 * @brief Return the drawable width with a margin to prevent terminal wrapping.
		 */
		std::size_t usableCols() const { return curSize_.cols > 1 ? curSize_.cols - 1 : 1; }

		/**
		 * @brief Clip the operation header to the available width after a resize.
		 */
		std::string resizeHeaderText() const {

			return job_.header.empty() ? std::string("\n") : clipText(job_.header, usableCols());

		}

		// ---- rendering ------------------------------------------------------

		/**
		 * @brief Snapshot the task outcomes and optional byte count for rendering.
		 */
		Counters readCounters() const {

			return {job_.completedTasks->load(std::memory_order_acquire),
				job_.failedTasks->load(std::memory_order_acquire),
				job_.skippedTasks ? job_.skippedTasks->load(std::memory_order_acquire) : 0,
				bytesTrackingEnabled_ ? job_.completedBytes->load(std::memory_order_acquire) : 0};

		}

		/**
		 * @brief Retains the last visible counters once cancellation begins. Check on
		 * both sides of the counter reads to reject updates made during cleanup.
		 */
		void captureLiveCounters() {

			if (GlobalState::g_operationCancelled.load(std::memory_order_acquire)) return;
			const Counters next = readCounters();
			if (!GlobalState::g_operationCancelled.load(std::memory_order_acquire)) {
				visibleCounters_ = next;
			}

		}

		/**
		 * @brief Return the elapsed duration used by the current progress frame.
		 */
		double elapsedSeconds() const {

			if (frozenElapsedSeconds_ >= 0.0) return frozenElapsedSeconds_;

			return std::chrono::duration_cast<std::chrono::milliseconds>(
			           std::chrono::high_resolution_clock::now() - startTime_).count() / 1000.0;

		}

		/**
		 * @brief Uses the same progress metric for live and interrupted reports.
		 */
		double overallProgress(const Counters& c, bool forceFull) const {

			if (forceFull) return 1.0;

			const double tasksProgress =
				job_.totalTasks > 0
				? (static_cast<double>(c.completed) + c.failed + c.skipped) / job_.totalTasks
				: 0.0;
			const double bytesProgress = bytesTrackingEnabled_ && job_.totalBytes > 0
				? static_cast<double>(c.bytes) / job_.totalBytes
				: 0.0;

			return std::clamp(std::max(tasksProgress, bytesProgress), 0.0, 1.0);

		}

		/**
		 * @brief Refresh the displayed byte count and throughput for the latest sample.
		 */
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

		/**
		 * @brief Returns the widest bar the bytes/speed lines allow.
		 */
		std::size_t bytesLinesMaxBar(std::size_t usable) const {

			const std::size_t sizeWidth =
				std::max<std::size_t>(totalBytesFormatted_.size(), 10);

			const std::size_t line2Text = 11 + sizeWidth + 1 + sizeWidth;
			const std::size_t line3Text = 7 + 10 + 2 + 6;
			const std::size_t textW = std::max(line2Text, line3Text);

			return usable > 3 + textW ? usable - 3 - textW : 0;

		}

		/**
		 * @brief Fit the bar into the available columns for the selected layout.
		 */
		int barWidthFor(
			std::size_t timeLen,
			std::size_t usable,
			bool useFinalLayout) const {

			const std::size_t taskDigits = numDigits(job_.totalTasks);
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

		/**
		 * @brief Compose the graphical bar and percentage for a progress frame.
		 */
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

			l1 << color << "] " << ctx.pctStr << "% (" << ctx.completedTasks << "/" << job_.totalTasks
			   << ") Time: " << ctx.timeStr << "s";

			return l1.str();

		}

		/**
		 * @brief Align secondary text with the progress display.
		 */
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

		/**
		 * @brief Format the processed task count for this frame.
		 */
		std::string buildProcessedLine(const LineContext& ctx) const {

			const std::string processed =
				"Processed: " +
				((ctx.useFinalLayout && !ctx.cancelled && visibleCounters_.skipped == 0)
						? totalBytesFormatted_
						: cachedCompletedBytesFormatted_) +
				"/" + totalBytesFormatted_;

			return indentedLine(processed, ctx);

		}

		/**
		 * @brief Format the throughput and byte totals for this frame.
		 */
		std::string buildSpeedLine(const LineContext& ctx) const {

			std::string speedLine = "Speed: ";

			if (ctx.useFinalLayout && !ctx.cancelled) {
				const std::size_t avgBytes =
					visibleCounters_.skipped == 0 ? job_.totalBytes : visibleCounters_.bytes;
				const double avgSpeed = ctx.elapsed > 0.0
					? static_cast<double>(avgBytes) / ctx.elapsed
					: 0.0;

				speedLine += formatSize(avgSpeed) + "/s (avg)";
			} else {
				speedLine += cachedSpeedFormatted_;
			}

			return indentedLine(speedLine, ctx);

		}

		/**
		 * @brief Compose the progress frame and track how many terminal lines it occupies.
		 */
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

				// Overwrite first, then erase stale trailing cells (also on
				// terminals without synchronized output).
				out += '\r';
				out += clipToWidth(lines[i], ctx.usableCols);
				out += "\033[K";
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

		/**
		 * @brief Capture the final outcome and elapsed time for subsequent repaints.
		 */
		void freezeFinalState() {

			frozenElapsedSeconds_ =
				std::chrono::duration_cast<std::chrono::milliseconds>(
					std::chrono::high_resolution_clock::now() - startTime_
				).count() / 1000.0;

			// Workers have joined. Use their final task and byte counters, not a
			// frame captured before the cancellation request.
			visibleCounters_ = readCounters();
			finalCompletedTasks_ = visibleCounters_.completed;
			const auto cancelled =
				job_.cancelledTasks ? job_.cancelledTasks->load(std::memory_order_acquire) : 0;
			const auto accounted = visibleCounters_.completed + visibleCounters_.failed + visibleCounters_.skipped;
			finalCancelled_ = job_.cancelledTasks
				? cancelled != 0
				: (accounted < job_.totalTasks &&
			          GlobalState::g_operationCancelled.load(std::memory_order_acquire));
			visibleCounters_.failed -= std::min(cancelled, visibleCounters_.failed);
			if (job_.syntheticTaskBytes && finalCancelled_) {
				visibleCounters_.bytes = visibleCounters_.completed + visibleCounters_.failed + visibleCounters_.skipped;
			}

			finalSnapTo100_ = (!finalCancelled_ && visibleCounters_.failed == 0);

		}

		/**
		 * @brief Append the outcome label chosen from the final task counts.
		 */
		void appendStatusLabel(std::ostream& s) const {

			const bool anyCompleted = visibleCounters_.completed > 0;

			if (finalCancelled_) {
				s << pc_.warning << "INTERRUPTED";
			} else if (visibleCounters_.failed > 0) {
				const bool partial = anyCompleted || visibleCounters_.skipped > 0;
				s << (partial ? pc_.warning : pc_.failure)
				  << (partial ? "PARTIAL" : "FAILED");
			} else if (!anyCompleted && job_.totalTasks > 0 && visibleCounters_.skipped == job_.totalTasks) {
				s << pc_.warning << "SKIPPED";
			} else {
				s << pc_.success << "COMPLETED";
			}

		}

		/**
		 * @brief Compose the final operation status and progress bar.
		 */
		std::string statusAndBar() {

			std::ostringstream s;

			s << "\r\033[2K" << color << " Status: " << job_.operation << color << " → ";

			appendStatusLabel(s);

			s << pc_.reset << '\n';
			s << render(finalSnapTo100_, true, finalCancelled_);

			return s.str();

		}

		/**
		 * @brief Display the frozen report using the latest terminal dimensions.
		 */
		void printFinalReport(bool resizedAtEnd) {

			std::ostringstream fin;


			if (resizedAtEnd) {
				fin << "\033[H\033[2J\033[3J"
					<< resizeHeaderText()
					<< "\033[1A";
			} else {
				fin << "\033[1J\033[" << lastRenderedLines_ << "A";
			}

			fin << statusAndBar();

			SyncOutput sync;
			std::cout << fin.str() << std::flush;

		}

		/**
		 * @brief Finalize the progress display and restore the editor.
		 */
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

		/**
		 * @brief Select interactive confirmation or automatic verbose reporting.
		 */
		void askVerbose() {

			if (!GlobalState::isNonInteractive.load()) {
				*job_.verbose = promptVerbose();
			} else {
				autoVerbose();
			}

		}

		/**
		 * @brief Enable verbose output for the noninteractive progress path.
		 */
		void autoVerbose() {

			disableInputForProgressBar(&oldt, &oldf);

			std::this_thread::sleep_for(std::chrono::milliseconds(500));

			restoreInput(&oldt, oldf);

			std::cout << "\033[?25h" << std::flush;

			*job_.verbose = true;

		}

		/**
		 * @brief Wrap the prompt text in editor-safe color sequences.
		 */
		std::string makePrompt(std::string_view text) const {

			std::string prompt("\001");
			appendText(prompt, {color, "\002", text, "\001", pc_.reset, "\002"});
			return prompt;

		}

		/**
		 * @brief Choose a confirmation prompt that fits the terminal width.
		 */
		std::string promptFor(int cols) const {

			using namespace std::string_view_literals;

			static constexpr auto fullText = "Display verbose output? (y/n): "sv;
			static constexpr auto shortText = "Verbose? (y/n): "sv;
			static constexpr auto tinyText = "y/n: "sv;

			if (cols >= static_cast<int>(fullText.size()) + 2) return makePrompt(fullText);

			if (cols >= static_cast<int>(shortText.size()) + 2) return makePrompt(shortText);

			return makePrompt(tinyText);

		}

		/**
		 * @brief Asks "Display verbose output?" and returns true for y/Y.
		 */
		bool promptVerbose() {

			std::cout << "\033[?25h" << std::flush;

			// Keep the dimensions of the final painted report. A resize between
			// that report and the prompt remains pending in the watcher's pipe.
			const std::string res = readAnswerWithResizeHook(lastSize_);

			return res == "y" || res == "Y";

		}

		/**
		 * @brief Read confirmation while routing resize events to the frozen report.
		 */
		std::string readAnswerWithResizeHook(const TermSize& startSize) {

			std::string prompt = promptFor(static_cast<int>(startSize.cols));
			std::function<void()> onResize = [&] { onPromptResize(prompt); };

			// Borrow the running watcher's self-pipe rather than installing
			// another signal handler. Suppress unrelated background refreshes,
			// as before, and restore every hook even if editing throws.
			ScopedOverride callback(g_progressResizeHook, &onResize);
			ScopedOverride event(editorEventHook, nullptr);
			ScopedOverride resize(editorResizeHook, progressResizeHookTrampoline);
			ScopedOverride wake(editorResizeWakeFd, watcher_.wakeFd());
			ScopedOverride safety(editorResizeSafetyCheck, true);
			ScopedOverride signals(editorCatchSigwinch, 0);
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

			SyncOutput sync;
			repaintReportBeforePrompt();
			editorForcedUpdateDisplay();

		}

		/**
		 * @brief Redraw the frozen report above the active confirmation prompt.
		 */
		void repaintReportBeforePrompt() {

			std::string body;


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

		const ProgressBarContext& job_;
		int processingBarWidth_;
		int finalBarWidth_ = 30;

		std::chrono::high_resolution_clock::time_point startTime_ =
			std::chrono::high_resolution_clock::now();

		bool bytesTrackingEnabled_;

		std::string totalBytesFormatted_;

		std::size_t lastCompletedBytes_ = std::numeric_limits<std::size_t>::max();

		std::string cachedCompletedBytesFormatted_ = "0.00 B";
		std::string cachedSpeedFormatted_ = "0.00 B/s";

		ProgressBarResizeWatcher watcher_;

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
 * A ProgressBarResizeWatcher installs a SIGWINCH handler (chained to the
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
 * @param context Progress counters, totals, flags and owned display text.
 */
void displayProgressBarWithSize(const ProgressBarContext& context) {
	ProgressBarSession session(context);
	session.run();
}

// Keep the std::thread constructor instantiation in a single translation unit.
/**
 * @brief Start the progress renderer with its own copy of the batch context.
 */
std::thread launchProgressBar(ProgressBarContext context) {

	return std::thread(displayProgressBarWithSize, std::move(context));

}

/**
 * @brief Configure the operation header and launch progress reporting unless silent.
 */
BatchProgress::BatchProgress(ProgressMode mode, std::string_view operation, std::size_t count,
	std::size_t bytes, bool& verbose, bool silent)
	: interactive(mode != ProgressMode::Cli) {

	if (silent) return;
	const bool mountList = mode == ProgressMode::MountList;
	const bool synthetic = !interactive && operation != "c2iso";
	const bool skips = mode != ProgressMode::FileOperation && operation != "umount";
	const auto tint = getOperationColor(operation);
	std::string label = std::string(tint).append(operation);
	std::ostringstream hdr;
	if (mountList)
		hdr << color << "\n";
	else
		hdr << "\n" << color;
	hdr << " Processing " << (count == 1 ? "task for " : "tasks for ") << label << color;
	// Interactive conversion labels historically restore the skin inside the label too.
	if (mode == ProgressMode::Conversion)
		hdr << color;
	hdr << "... (" << UI::Palette::Red << "Ctrl+c" << color << ":cancel)\n";
	label.append(mode == ProgressMode::Conversion ? color : std::string_view(UI::Palette::BoldReset));
	const auto header = hdr.str();
	if (!mountList)
		clearScrollBuffer();
	std::cout << header;
	renderer =
		launchProgressBar(ProgressBarContext{.completedBytes = mountList ? nullptr : &results.completedBytes,
			.totalBytes = synthetic ? count : bytes,
			.completedTasks = &results.completedTasks,
			.failedTasks = &results.failedTasks,
			.totalTasks = count,
			.isComplete = &complete,
			.verbose = &verbose,
			.operation = std::move(label),
			.header = header,
			.skippedTasks = skips ? &results.skippedTasks : nullptr,
			.cancelledTasks = &results.cancelledTasks,
			.syntheticTaskBytes = synthetic});

}

/**
 * @brief Signal completion and join the progress renderer.
 */
void BatchProgress::finish() {

	if (!renderer.joinable()) return;
	complete.store(true);
	if (interactive)
		std::signal(posix::kSIGINT, posix::ignoreSignal());
	renderer.join();

}
