// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../common/testHarness.h"
#include "../common/terminalSync.h"


namespace isocmd_tests::terminal_detail {
		using Clock = std::chrono::steady_clock;
		using namespace std::chrono_literals;

		/**
		 * Own the PTY and child on every exit path, including failed assertions.
		 */
		class TerminalSession {
			int fd_ = -1;
			posix::pid_t pid_ = -1;
			const Clock::time_point deadline_ = Clock::now() + 90s;

			/**
			 * @brief Report a terminal test failure with the available diagnostics.
			 */
			[[noreturn]] static void fail(const char* operation) {
				throw std::system_error(posix::error(), std::generic_category(), operation);
			}

			/**
			 * @brief Collect the remaining terminal output after child termination.
			 */
			bool drainExitOutput() {
				posix::pollfd pfd{fd_, posix::kPOLLIN, 0};
				const int ready = posix::poll(&pfd, 1, 10);
				if (ready < 0) {
					if (posix::error() == posix::kEINTR) {
						return false;
					}
					fail("poll during child exit");
				}
				if (ready == 0) {
					return false;
				}
				if (pfd.revents & posix::kPOLLNVAL) {
					throw std::runtime_error("invalid PTY during child exit");
				}
				if (!(pfd.revents & (posix::kPOLLIN | posix::kPOLLHUP | posix::kPOLLERR))) {
					return false;
				}
				char buffer[8192];
				const auto count = posix::read(fd_, buffer, sizeof(buffer));
				if (count < 0 && (posix::error() == posix::kEINTR || posix::error() == posix::kEAGAIN)) {
					return false;
				}
				if (count == 0 || (count < 0 && posix::error() == posix::kEIO)) {
					return true;
				}
				if (count < 0) {
					fail("read PTY during child exit");
				}
				output.append(buffer, static_cast<std::size_t>(count));
				return false;
			}

		public:
			std::string output;
			std::string filterLabel;

			/**
			 * @brief Start a child process on an isolated pseudo-terminal.
			 */
			explicit TerminalSession(const char* binary, const char* argument = "--terminal-child", unsigned short cols = 80) {
				// forkpty establishes a controlling terminal and initial dimensions
				// before the child can initialize the production resize watcher.
				posix::winsize size{};
				size.ws_row = 24;
				size.ws_col = cols;
				char* const args[] = {const_cast<char*>(binary),
					const_cast<char*>(argument), nullptr};
				pid_ = posix::forkpty(&fd_, nullptr, nullptr, &size);
				if (pid_ < 0) {
					fail("forkpty");
				}
				if (pid_ == 0) {
					posix::execv(binary, args);
					posix::_exit(127);
				}
			}

			/**
			 * @brief Disallow copy construction of this TerminalSession instance.
			 */
			TerminalSession(const TerminalSession&) = delete;

			/**
			 * @brief Disallow copy assignment of this TerminalSession instance.
			 */
			TerminalSession& operator=(const TerminalSession&) = delete;

			/**
			 * @brief Reap the child process and release the pseudo-terminal.
			 */
			~TerminalSession() {
				if (pid_ > 0) {
					posix::kill(pid_, posix::kSIGKILL);
					while (posix::waitpid(pid_, nullptr, 0) < 0 && posix::error() == posix::kEINTR) {}
				}
				if (fd_ >= 0) {
					posix::close(fd_);
				}
			}

			/**
			 * @brief Read the terminal until the expected output appears or the deadline expires.
			 */
			std::size_t waitFor(std::string_view marker, std::size_t start = 0) {
				const auto limit = std::min(deadline_, Clock::now() + 8s);
				for (;;) {
					if (const auto pos = output.find(marker, start); pos != std::string::npos) {
						return pos + marker.size();
					}
					const auto remaining = limit - Clock::now();
					if (remaining <= Clock::duration::zero()) {
						throw std::runtime_error("timed out waiting for " + std::string(marker));
					}
					const auto ms = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
					posix::pollfd pfd{fd_, posix::kPOLLIN, 0};
					const int ready = posix::poll(&pfd, 1, static_cast<int>(ms));
					if (ready < 0) {
						if (posix::error() == posix::kEINTR) {
							continue;
						}
						fail("poll");
					}
					if (ready == 0) {
						continue;
					}
					char buffer[8192];
					const auto count = posix::read(fd_, buffer, sizeof(buffer));
					if (count < 0 && posix::error() == posix::kEINTR) {
						continue;
					}
					if (count == 0 || (count < 0 && posix::error() == posix::kEIO)) {
						throw std::runtime_error("PTY closed before " + std::string(marker));
					}
					if (count < 0) {
						fail("read PTY");
					}
					output.append(buffer, static_cast<std::size_t>(count));
				}
			}

			/**
			 * @brief Write simulated keyboard input to the child terminal.
			 */
			void send(std::string_view input) {
				while (!input.empty()) {
					const auto count = posix::write(fd_, input.data(), input.size());
					if (count < 0 && posix::error() == posix::kEINTR) {
						continue;
					}
					if (count < 0) {
						fail("write PTY");
					}
					if (count == 0) {
						throw std::runtime_error("zero-length PTY write");
					}
					input.remove_prefix(static_cast<std::size_t>(count));
				}
			}

			/**
			 * @brief Change the pseudo-terminal dimensions and trigger a resize event.
			 */
			void resize(unsigned short rows, unsigned short cols) {
				posix::winsize size{};
				size.ws_row = rows;
				size.ws_col = cols;
				// The kernel delivers SIGWINCH to the foreground process group.
				if (posix::ioctl(fd_, posix::kTIOCSWINSZ, &size) < 0) {
					fail("TIOCSWINSZ");
				}
			}

			/**
			 * @brief Wait for the terminal child and verify its exit status.
			 */
			void waitForExit() {
				const auto limit = std::min(deadline_, Clock::now() + 8s);
				bool reaped = false;
				bool eof = false;
				int status = 0;
				// Keep consuming output while waiting for the child. A full PTY can
				// otherwise block line editor cleanup or sanitizer diagnostics indefinitely.
				// Drain after waitpid as well so failure diagnostics include the tail.
				while (!reaped || !eof) {
					if (!reaped) {
						const auto result = posix::waitpid(pid_, &status, posix::kWNOHANG);
						if (result == pid_) {
							pid_ = -1;
							reaped = true;
						} else if (result < 0 && posix::error() != posix::kEINTR) {
							fail("waitpid");
						}
					}
					if (reaped && eof) {
						break;
					}
					if (Clock::now() >= limit) {
						throw std::runtime_error(reaped ? "PTY did not close after child exit" : "child did not exit");
					}
					if (eof) {
						std::this_thread::sleep_for(10ms);
						continue;
					}
					eof = drainExitOutput();
				}
				if (!posix::exited(status) || posix::exitStatus(status) != 0) {
					throw std::runtime_error("child exit status: " + std::to_string(status));
				}
			}
		};

		/**
		 * Keep terminal control sequences from affecting failure diagnostics.
		 */
		/**
		 * @brief Print captured terminal bytes for troubleshooting a failed expectation.
		 */
		inline void printOutput(std::string_view output) {
			constexpr char hex[] = "0123456789abcdef";
			std::cerr << "PTY output: ";
			for (unsigned char c : output) {
				if (c >= 32 && c < 127) {
					std::cerr << static_cast<char>(c);
				} else {
					std::cerr << "\\x" << hex[c >> 4] << hex[c & 15];
				}
			}
			std::cerr << '\n';
		}

		/**
		 * @brief Advances to the end of a CSI sequence, or the end of the input.
		 */
		inline void skipCsi(std::string_view raw, std::size_t& i) {
			i += 2;
			while (i < raw.size() && !(raw[i] >= 0x40 && raw[i] <= 0x7e)) {
				++i;
			}
		}

		/**
		 * @brief Advances to the BEL terminator of a test OSC marker, or the end of the input.
		 */
		inline void skipOsc(std::string_view raw, std::size_t& i) {
			while (i + 1 < raw.size() && raw[i + 1] != '\a') {
				++i;
			}
			if (i + 1 < raw.size()) {
				++i;
			}
		}

		/**
		 * Strip CSI, test OSC markers and line editor delimiters; keep UTF-8 glyphs.
		 */
		/**
		 * @brief Return captured terminal text with display escapes removed.
		 */
		inline std::string plain(std::string_view raw) {
			std::string result;
			for (std::size_t i = 0; i < raw.size(); ++i) {
				const unsigned char c = raw[i];
				if (c == 27 && i + 1 < raw.size() && raw[i + 1] == '[') {
					skipCsi(raw, i);
				} else if (c == 27 && i + 1 < raw.size() && raw[i + 1] == ']') {
					skipOsc(raw, i);
				} else if (c != 1 && c != 2 && c != '\r') {
					result += raw[i];
				}
			}
			return result;
		}

		/**
		 * @brief Check whether the expected text occurs in the captured output.
		 */
		inline bool has(std::string_view s, std::string_view word) {
			return s.find(word) != std::string_view::npos;
		}

		/**
		 * Isolate the latest full list redraw rather than matching stale scrollback.
		 */
		/**
		 * @brief Extract the current list frame from terminal output.
		 */
		inline std::string listFrame(const TerminalSession& term, std::size_t start, std::size_t end) {
			const auto clear = term.output.rfind("\033[2J\033[3J\033[H", end);
			if (clear != std::string::npos && clear >= start) {
				start = clear;
			}
			return plain(std::string_view(term.output).substr(start, end-start));
		}

		/**
		 * The test-only link wrappers distinguish a new line-editor session from
		 * redisplays of the previous one, and a real pause from a progress frame.
		 * Wait for the complete input row as well, not merely entry to line editor.
		 */
		enum class Prompt { input, filter, pause };
		inline constexpr auto inputPrompt = Prompt::input;
		inline constexpr auto filterPrompt = Prompt::filter;
		inline constexpr auto pausePrompt = Prompt::pause;

		inline constexpr std::string_view rowEnd = "\033[K\r";

		/**
		 * @brief Wait until the expected input line has been rendered.
		 */
		inline std::size_t waitForInputRow(TerminalSession& term, std::size_t start) {
			return term.waitFor(rowEnd, start);
		}

		/**
		 * @brief Wait for a new prompt after the previous input was submitted.
		 */
		inline std::size_t waitForNewInput(TerminalSession& term, std::size_t start = 0) {
			return waitForInputRow(term, term.waitFor(terminal_sync::input, start));
		}

		/**
		 * A prompt frame must not commit before its input row has been painted.
		 */
		/**
		 * @brief Check that the input prompt arrives in a synchronized frame.
		 */
		inline std::size_t waitForAtomicPrompt(TerminalSession& term, std::size_t start = 0) {
			constexpr std::string_view beginSeq = "\033[?2026h", endSeq = "\033[?2026l";
			const auto row = waitForNewInput(term, start);
			const auto begin = term.output.rfind(beginSeq, row);
			CHECK(begin != std::string::npos && begin >= start);
			const auto commit = term.waitFor(endSeq, begin);
			CHECK(commit - endSeq.size() >= row);
			return row;
		}

		/**
		 * @brief Extract the input row while retaining its terminal escape sequences.
		 */
		inline std::string_view rawInputRow(std::string_view output, std::size_t end) {
			CHECK(end >= rowEnd.size() && end <= output.size());
			const auto stop = end - rowEnd.size();
			CHECK(output.substr(stop, rowEnd.size()) == rowEnd);
			CHECK(stop > 0);
			const auto start = output.rfind('\r', stop - 1);
			CHECK(start != std::string_view::npos);
			return output.substr(start + 1, stop - start - 1);
		}

		/**
		 * @brief Extract the visible text of the input row.
		 */
		inline std::string inputRow(const TerminalSession& term, std::size_t end) {
			return plain(rawInputRow(term.output, end));
		}

		/**
		 * @brief Synchronize the test driver with the next interactive step.
		 */
		inline std::size_t waitForStepPrompt(TerminalSession& term, Prompt prompt, std::size_t start) {
			if (prompt == pausePrompt) {
				return term.waitFor(terminal_sync::pause, start);
			}
			const auto end = waitForNewInput(term, start);
			if (prompt == filterPrompt) {
				term.filterLabel = inputRow(term, end);
				CHECK(!term.filterLabel.empty());
			}
			return end;
		}

		/**
		 * A resize does not start a new line-editor session. Require a completed
		 * input row (and, where appropriate, the caller's repaint evidence).
		 */
		/**
		 * @brief Wait for the resized prompt and verify its retained input.
		 */
		inline std::size_t waitForRepaintedInput(TerminalSession& term, std::size_t start) {
			const auto begin = term.waitFor("\033[?2026h", start);
			constexpr std::string_view endSeq = "\033[?2026l";
			const auto commit = term.waitFor(endSeq, begin) - endSeq.size();
			CHECK(term.output.find("\033[?2026h", begin) >= commit);
			// Progress rows also end in EL followed by the PTY's CRLF.
			// The prompt is the last row in the committed repaint.
			const auto frame = std::string_view(term.output).substr(begin, commit-begin);
			const auto row = frame.rfind(rowEnd);
			CHECK(row != std::string_view::npos);
			const auto tail = frame.substr(row + rowEnd.size());
			CHECK(tail.find('\n') == std::string_view::npos);
			return begin + row + rowEnd.size();
		}

		/**
		 * The empty input row gives us the actual label, whatever its wording.
		 * Match only the editable portion after each completed preview repaint.
		 */
		/**
		 * @brief Extract the frame associated with the current filter query.
		 */
		inline std::string queryFrame(TerminalSession& term, std::size_t start, std::string_view query,
			bool visibleTail = false) {
			CHECK(!term.filterLabel.empty());
			for (;;) {
				const auto begin = term.waitFor("\033[?2026h", start);
				constexpr std::string_view endSeq = "\033[?2026l";
				const auto painted = term.waitFor(endSeq, begin);
				const auto commit = painted - endSeq.size();
				// A cursor-only edit also has a synchronized frame now. Only a
				// full list repaint can satisfy a preview-frame assertion.
				const auto clear = term.output.find("\033[2J\033[3J\033[H", begin);
				if (clear < commit) {
					const auto rowMarker = term.output.find(rowEnd, clear);
					CHECK(rowMarker < commit && rowMarker + rowEnd.size() <= commit);
					CHECK(term.output.find("\033[?2026h", begin) >= commit);
					const auto end = rowMarker + rowEnd.size();
					const auto row = inputRow(term, end);
					if (row.starts_with(term.filterLabel)) {
						const auto input = std::string_view(row).substr(term.filterLabel.size());
						if (visibleTail ? input.ends_with(query) : input == query) {
							return listFrame(term, begin, end);
						}
					}
				}
				start = painted;
			}
		}

		/**
		 * @brief Locate the visible screen contents after the last redraw.
		 */
		inline std::string screenFrame(TerminalSession& term, std::size_t& start, std::string_view expected) {
			try {
				for (;;) {
					const auto begin = term.waitFor("\033[?2026h", start);
					const auto end = term.waitFor("\033[?2026l", begin);
					auto frame = plain(std::string_view(term.output).substr(begin, end-begin));
					start = end;
					if (has(frame, expected)) {
						return frame;
					}
				}
			} catch (const std::exception& e) {
				throw std::runtime_error("waiting for screen frame containing '" +
					std::string(expected) + "': " + e.what());
			}
		}

		/**
		 * Each extended workflow runs in a fresh runner sandbox and launches
		 * the real menu binary. Never point destructive commands at user data.
		 */
		/**
		 * @brief Create the isolated home directory used by a menu workflow.
		 */
		inline fs::path workflowHome() {
			const char* sandbox = std::getenv("ISOCMD_TEST_SANDBOX");
			const char* home = std::getenv("HOME");
			CHECK(sandbox && home && posix::geteuid() != 0);
			CHECK(fs::path(home) == fs::path(sandbox)/"home");
			CHECK(fs::is_directory(home) && !fs::is_symlink(home));
			return home;
		}

		inline constexpr auto mainPrompt = inputPrompt;
		inline constexpr auto selectionPrompt = inputPrompt;
		inline constexpr auto valuePrompt = inputPrompt;
		inline constexpr auto continuePrompt = pausePrompt;
		inline constexpr auto returnPrompt = pausePrompt;

		/**
		 * @brief Advance the terminal fixture through one input and output exchange.
		 */
		inline std::string step(TerminalSession& term, std::string_view input, Prompt marker) {
			const auto start = term.output.size();
			term.send(input);
			const auto end = waitForStepPrompt(term, marker, start);
			return plain(std::string_view(term.output).substr(start, end-start));
		}

		/**
		 * Use raw PTY output: stripping CSI would hide stale or incorrect palettes.
		 */
		/**
		 * @brief Send a workflow action and retain the unstripped terminal response.
		 */
		inline std::string rawStep(TerminalSession& term, std::string_view input, Prompt marker) {
			const auto start = term.output.size();
			term.send(input);
			const auto end = waitForStepPrompt(term, marker, start);
			return term.output.substr(start, end-start);
		}

		/**
		 * @brief Wait for the expected state of a workflow step.
		 */
		inline void expectStep(TerminalSession& term, std::string_view input,
			Prompt marker, std::string_view expected) {
			const auto frame = step(term, input, marker);
			if (!has(frame, expected)) {
				throw std::runtime_error("expected '" + std::string(expected) +
					"' before the next input wait");
			}
		}

		/**
		 * @brief Run a scripted menu scenario in an isolated terminal session.
		 */
		template<class Workflow>
		inline void runMenuWorkflow(const char* binary, Workflow workflow) {
			TerminalSession term(binary, nullptr, 120);
			try {
				CHECK(has(listFrame(term, 0, waitForNewInput(term)), "Main Menu"));
				workflow(term);
				term.send("5\n");
				term.waitForExit();
			} catch (...) { printOutput(term.output); throw; }
		}

		/**
		 * @brief Read persisted text as individual lines for comparison.
		 */
		inline std::vector<std::string> fileLines(const fs::path& file) {
			std::vector<std::string> lines;
			std::istringstream stream(readFile(file));
			for (std::string line; std::getline(stream, line);) {
				if (!line.empty()) {
					lines.push_back(line);
				}
			}
			std::sort(lines.begin(), lines.end());
			return lines;
		}
} // namespace isocmd_tests::terminal_detail
