// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file resizeChannel.cppm
 * @brief Self-pipe notifications for terminal resize events.
 *
 * Each owner has a separate channel so a resize handler can wake the
 * corresponding display loop.
 */

export module isocmd.frontend.common.terminal.resizeChannel;

import std;
import isocmd.backend.platform.posix;

/** @brief Identify the screen whose self-pipe receives a resize notification. */
export enum class ResizeOwner {
	List,
	Progress,
	Confirmation,
	Writer,
	Pause,
	Editor
};

/**
 * @brief Each screen type has a distinct signal trampoline so nested screens can
 * forward SIGWINCH to their predecessor. Only the UI owner installs or stops it.
 */
export template <ResizeOwner owner> class ResizeChannel {
	static constexpr bool persistent =
		owner == ResizeOwner::List || owner == ResizeOwner::Pause || owner == ResizeOwner::Editor;
	static_assert(std::atomic<int>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);
	inline static std::atomic<int> writer{-1}, users{0};
	inline static std::atomic<bool> dirty{false};
	inline static posix::SignalAction previous{};
	inline static int reader = -1;
	inline static bool active = false;

	/**
	 * @brief Notify this resize listener and forward the signal to the previous handler.
	 */
	static void handle(int sig, posix::siginfo_t* info, void* context) noexcept {
		notify('w');
		if (posix::signalHandler(previous) == posix::defaultSignal() ||
			posix::signalHandler(previous) == posix::ignoreSignal()) {
			return;
		}
		if (previous.sa_flags & posix::kSA_SIGINFO) {
			if (auto fn = posix::signalAction(previous)) {
				fn(sig, info, context);
			}
		} else {
			posix::signalHandler(previous)(sig);
		}
	}

	/**
	 * @brief Retire transient descriptors after all in-flight signal writers have finished.
	 */
	static void closePipe() {
		if constexpr (persistent) {
			// Reuse the process-wide pipe between prompts.
			return;
		}
		const int fd = writer.exchange(-1);
		// Invalidate first. A handler that observed the old descriptor must finish
		// writing before either end can be reused by an unrelated operation.
		while (users.load()) {
			std::this_thread::yield();
		}
		if (fd >= 0) {
			posix::close(fd);
		}
		if (reader >= 0) {
			posix::close(std::exchange(reader, -1));
		}
	}

	/**
	 * @brief Create the wake pipe and configure the reader for the selected screen.
	 */
	static bool preparePipe() {
		if (reader >= 0) {
			return true;
		}
		int pair[2];
		if (posix::pipe2(pair, posix::kO_NONBLOCK | posix::kO_CLOEXEC)) {
			return false;
		}
		reader = pair[0];
		writer.store(pair[1]);
		// The writer relay sleeps in read(). All other clients poll and drain.
		if constexpr (owner == ResizeOwner::Writer) {
			if (posix::fcntl(reader, posix::kF_SETFL, 0) < 0) {
				closePipe();
				return false;
			}
		}
		return true;
	}

public:
	/**
	 * @brief Install the screen's resize handler and report whether it became active.
	 */
	static bool start() {
		if (active) {
			if constexpr (owner == ResizeOwner::Progress) {
				return false;
			}
			std::terminate();
		}
		if (!preparePipe() && (!persistent || owner == ResizeOwner::Editor)) {
			return false;
		}
		if constexpr (owner == ResizeOwner::Pause || owner == ResizeOwner::Editor) {
			drain();
		}
		posix::SignalAction action{};
		if constexpr (owner == ResizeOwner::Pause || owner == ResizeOwner::Editor) {
			// Pause uses ppoll and a temporary signal mask, with no chaining or restart.
			posix::signalHandler(action) = [](int) noexcept {
				notify();
			};
			if constexpr (owner == ResizeOwner::Editor) {
				action.sa_flags = posix::kSA_RESTART;
			}
		} else {
			posix::signalAction(action) = handle;
			action.sa_flags = posix::kSA_SIGINFO | posix::kSA_RESTART;
		}
		posix::sigemptyset(&action.sa_mask);
		active = posix::sigaction(posix::kSIGWINCH, &action, &previous) == 0;
		if (!active) {
			closePipe();
		}
		return active;
	}

	/**
	 * @brief Restore the previous signal action and release transient wake descriptors.
	 */
	static void stop() {
		if (!std::exchange(active, false)) {
			return;
		}
		posix::sigaction(posix::kSIGWINCH, &previous, nullptr);
		closePipe();
	}

	/**
	 * @brief Return the active wake descriptor or a negative value when polling is required.
	 */
	static int fd() { return active ? reader : -1; }

	/**
	 * @brief Consume outstanding wake bytes and clear the pending resize flag.
	 */
	static bool drain()
		requires(owner != ResizeOwner::Writer) {
		if (reader >= 0) {
			char bytes[64];
			posix::ssize_t n;
			do {
				n = posix::read(reader, bytes, sizeof bytes);
			} while (n > 0 || (n < 0 && posix::error() == posix::kEINTR));
		}
		return pending();
	}

	/**
	 * @brief Report whether the current screen owns an installed resize handler.
	 */
	static bool installed() { return active; }

	/**
	 * @brief Read and clear the pending resize flag atomically.
	 */
	static bool pending() { return dirty.exchange(false, std::memory_order_acquire); }

	/**
	 * @brief Signal-safe. A full nonblocking pipe is already readable.
	 */
	static void notify(char byte = 'w') noexcept {
		const int saved = posix::error();
		if (byte == 'w') {
			dirty.store(true, std::memory_order_release);
		}
		users.fetch_add(1);
		const int fd = writer.load();
		if (fd >= 0) {
			posix::ssize_t n;
			do {
				n = posix::write(fd, &byte, 1);
			} while (n < 0 && posix::error() == posix::kEINTR);
		}
		users.fetch_sub(1);
		posix::error() = saved;
	}
};
