// SPDX-License-Identifier: GPL-3.0-or-later

/** @file resizeChannel.cpp
 * @brief Exercise resize notification lifecycle, chaining and pipe saturation.
 */
#include "../common/testHarness.h"
import isocmd.frontend.common.terminal.resizeChannel;

namespace isocmd_tests {
namespace {
	volatile std::sig_atomic_t calls = 0;
	void previousHandler(int) { calls = calls + 1; }
	void previousInfo(int sig, posix::siginfo_t*, void*) { previousHandler(sig); }

	struct RestoreSignal {
		posix::SignalAction old{};
		RestoreSignal() { CHECK(posix::sigaction(posix::kSIGWINCH, nullptr, &old) == 0); }
		~RestoreSignal() { posix::sigaction(posix::kSIGWINCH, &old, nullptr); }
	};

	template<ResizeOwner owner> struct StopChannel {
		~StopChannel() { ResizeChannel<owner>::stop(); }
	};

	bool readable(int fd) {
		posix::pollfd p{fd, posix::kPOLLIN, 0};
		CHECK(posix::poll(&p, 1, 0) >= 0);
		return (p.revents & posix::kPOLLIN) != 0;
	}

	template<ResizeOwner owner> void checkWake(int fd) {
		using C = ResizeChannel<owner>;
		if constexpr (owner == ResizeOwner::Writer) {
			char byte{};
			CHECK(posix::read(fd, &byte, 1) == 1 && byte == 'w');
			CHECK(C::pending() && !C::pending());
			const int flags = posix::fcntl(fd, posix::kF_GETFL);
			CHECK(flags >= 0 && !(flags & posix::kO_NONBLOCK));
		} else {
			CHECK(C::drain() && !C::drain());
			CHECK(!readable(fd));
		}
	}

	template<ResizeOwner owner> void lifecycle(bool persistent, bool chains) {
		using C = ResizeChannel<owner>;
		StopChannel<owner> cleanup;
		C::stop();
		CHECK(!C::installed() && C::fd() == -1);
		C::notify();
		CHECK(C::pending() && !C::pending());
		CHECK(C::start());
		const int fd = C::fd();
		CHECK(C::installed() && fd >= 0);
		if constexpr (owner == ResizeOwner::Progress) {
			CHECK(!C::start());
		}
		if constexpr (owner != ResizeOwner::Writer) {
			C::drain();
			CHECK(!readable(fd));
			C::notify('x');
			CHECK(readable(fd) && !C::drain());
			CHECK(!readable(fd));
		}
		const auto before = calls;
		CHECK(std::raise(posix::kSIGWINCH) == 0);
		CHECK(calls == before + (chains ? 1 : 0));
		CHECK(readable(fd));
		checkWake<owner>(fd);
		C::stop(); C::stop();
		CHECK(!C::installed() && C::fd() == -1);
		CHECK((posix::fcntl(fd, posix::kF_GETFL) >= 0) == persistent);
		CHECK(C::start());
		if (persistent) {
			CHECK(C::fd() == fd);
		}
		C::stop();
		const auto restored = calls;
		CHECK(std::raise(posix::kSIGWINCH) == 0 && calls == restored + 1);
	}
} // namespace

void resizeChannels() {
	RestoreSignal restore;
	posix::SignalAction action{};
	posix::sigemptyset(&action.sa_mask);
	posix::signalHandler(action) = previousHandler;
	CHECK(posix::sigaction(posix::kSIGWINCH, &action, nullptr) == 0);
	lifecycle<ResizeOwner::List>(true, true);
	lifecycle<ResizeOwner::Progress>(false, true);
	lifecycle<ResizeOwner::Confirmation>(false, true);
	lifecycle<ResizeOwner::Writer>(false, true);
	lifecycle<ResizeOwner::Pause>(true, false);
	lifecycle<ResizeOwner::Editor>(true, false);

	using Outer = ResizeChannel<ResizeOwner::List>;
	using Inner = ResizeChannel<ResizeOwner::Progress>;
	StopChannel<ResizeOwner::List> outerCleanup;
	StopChannel<ResizeOwner::Progress> innerCleanup;
	posix::signalAction(action) = previousInfo;
	action.sa_flags = posix::kSA_SIGINFO;
	CHECK(posix::sigaction(posix::kSIGWINCH, &action, nullptr) == 0);
	CHECK(Outer::start()); Outer::drain();
	CHECK(Inner::start()); Inner::drain();
	const auto before = calls;
	CHECK(std::raise(posix::kSIGWINCH) == 0);
	CHECK(calls == before + 1 && Outer::drain() && Inner::drain());
	Inner::stop();
	CHECK(std::raise(posix::kSIGWINCH) == 0 && Outer::drain());
	Outer::stop();

	// A saturated nonblocking pipe must never lose the pending resize flag.
	posix::signalHandler(action) = posix::ignoreSignal(); action.sa_flags = 0;
	CHECK(posix::sigaction(posix::kSIGWINCH, &action, nullptr) == 0);
	CHECK(Inner::start());
	for (int i = 0; i < 131072; ++i) {
		Inner::notify('x');
	}
	posix::error() = posix::kEINTR;
	Inner::notify();
	CHECK(posix::error() == posix::kEINTR);
	CHECK(readable(Inner::fd()) && Inner::drain() && !Inner::drain());
	CHECK(std::raise(posix::kSIGWINCH) == 0 && Inner::drain());
	Inner::stop();
	posix::signalHandler(action) = posix::defaultSignal();
	CHECK(posix::sigaction(posix::kSIGWINCH, &action, nullptr) == 0);
	CHECK(Inner::start());
	CHECK(std::raise(posix::kSIGWINCH) == 0 && Inner::drain());
	Inner::stop();
}
} // namespace isocmd_tests
