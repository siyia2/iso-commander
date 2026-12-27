// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file deviceMonitor.cpp
 * @brief Exercise production monitor I/O with local datagrams and scoped syscall faults.
 */

#include <linux/netlink.h>
#include <fcntl.h>
#include "../common/monitorIo.h"
#include "../common/testHarness.h"

import isocmd.frontend.tui.write2usb.monitor;

namespace {
	using WriteDeviceMonitor::Monitor;

	/** @brief Supply one simulated notification source on the calling thread only. */
	struct Fixture;
	thread_local Fixture* fixture = nullptr;

	struct Fixture {
		int device = -1, peer = -1, mounts = -1;
		int receives = 0, polls = 0, receiveError = 0, pollError = 0;
		short deviceEvents = 0, mountEvents = 0;
		bool denySocket = false, denyBind = false;
		bool shortSender = false;
		int boundDevice = -1;
		::socklen_t bindSize = 0;
		unsigned bindFamily = 0, bindGroups = 0;
		unsigned sender = 0;

		/** @brief Enable interception only for this fixture's lifetime. */
		Fixture() {
			CHECK(!fixture);
			fixture = this;
		}

		Fixture(const Fixture&) = delete;
		Fixture& operator=(const Fixture&) = delete;

		/** @brief The monitor owns the receiving end and the mount descriptor. */
		~Fixture() {
			fixture = nullptr;
			if (peer >= 0) {
				posix::close(peer);
			}
		}

		/** @brief Queue one datagram with its final NUL byte intact. */
		void send(std::string_view bytes) const {
			CHECK(posix::write(peer, bytes.data(), bytes.size()) == static_cast<::ssize_t>(bytes.size()));
		}
	};
} // namespace

namespace isocmd_tests::monitorIo {
	/** @brief Replace only the kernel uevent subscription with a private datagram pair. */
	int socket(int domain, int type, int protocol) {
		if (!fixture || domain != AF_NETLINK || protocol != NETLINK_KOBJECT_UEVENT) {
			return ::socket(domain, type, protocol);
		}
		if (fixture->denySocket) {
			posix::error() = posix::kEACCES;
			return -1;
		}
		int pair[2];
		if (::socketpair(AF_UNIX, type, 0, pair) != 0) {
			return -1;
		}
		fixture->peer = pair[1];
		fixture->device = pair[0];
		return pair[0];
	}

	/** @brief Verify the kernel multicast group without binding a real netlink socket. */
	int bind(int fd, const ::sockaddr* address, ::socklen_t size) {
		if (!fixture) {
			return ::bind(fd, address, size);
		}
		fixture->bindSize = size;
		if (fixture->denyBind || fd != fixture->device || !address || size != sizeof(sockaddr_nl)) {
			posix::error() = posix::kEACCES;
			return -1;
		}
		// The monitor passes a sockaddr_nl through the generic socket interface.
		const auto& request = *reinterpret_cast<const sockaddr_nl*>(address);
		fixture->bindFamily = request.nl_family;
		fixture->bindGroups = request.nl_groups;
		fixture->boundDevice = fd;
		return 0;
	}

	/** @brief Keep actual socket readiness and substitute deterministic mount notifications. */
	int poll(::pollfd* fds, ::nfds_t count, int timeout) {
		if (!fixture || count != 2 || timeout != 0 || fds[0].events != posix::kPOLLIN ||
			fds[1].events != posix::kPOLLPRI || (fds[0].fd >= 0 && fds[0].fd != fixture->device)) {
			return ::poll(fds, count, timeout);
		}
		++fixture->polls;
		fixture->mounts = fds[1].fd;
		if (fixture->pollError) {
			posix::error() = std::exchange(fixture->pollError, 0);
			return -1;
		}
		if (::poll(fds, 1, 0) < 0) {
			return -1;
		}
		fds[0].revents |= std::exchange(fixture->deviceEvents, 0);
		fds[1].revents = fds[1].fd < 0 ? 0 : std::exchange(fixture->mountEvents, 0);
		return (fds[0].revents != 0) + (fds[1].revents != 0);
	}

	/** @brief Preserve actual receive length and truncation, supplying netlink sender metadata. */
	::ssize_t recvfrom(int fd, void* data, std::size_t size, int flags,
		::sockaddr* address, ::socklen_t* length) {
		if (!fixture || fd != fixture->device) {
			return ::recvfrom(fd, data, size, flags, address, length);
		}
		++fixture->receives;
		if (fixture->receiveError) {
			posix::error() = std::exchange(fixture->receiveError, 0);
			return -1;
		}
		const auto n = ::recvfrom(fd, data, size, flags, nullptr, nullptr);
		if (n >= 0 && address && length && *length >= sizeof(sockaddr_nl)) {
			auto& sender = *reinterpret_cast<sockaddr_nl*>(address);
			sender = {};
			sender.nl_family = AF_NETLINK;
			sender.nl_pid = fixture->sender;
			*length = sizeof(sender) - fixture->shortSender;
		}
		return n;
	}
} // namespace isocmd_tests::monitorIo

namespace isocmd_tests {
	namespace {
		using namespace std::string_view_literals;
		constexpr auto usb = "ACTION=add\0SUBSYSTEM=block\0DEVPATH=/devices/usb1/1-1/block/sdb\0"sv;
		constexpr auto loop = "ACTION=change\0SUBSYSTEM=block\0DEVPATH=/devices/virtual/block/loop0\0"sv;

		/** @brief Check both flags from the same poll, including the absence of spurious changes. */
		void expect(Monitor& monitor, bool devices, bool mounts) {
			const auto changes = monitor.changes();
			CHECK(changes.devices == devices);
			CHECK(changes.mounts == mounts);
		}

		/** @brief Test descriptor flags, subscription, idle polls and cleanup across prompts. */
		void lifecycle() {
			for (int i = 0; i < 16; ++i) {
				Fixture f;
				{
					Monitor monitor(true);
					CHECK(f.device >= 0);
					CHECK(f.bindSize == sizeof(sockaddr_nl));
					CHECK(f.boundDevice == f.device);
					CHECK(f.bindFamily == AF_NETLINK);
					CHECK(f.bindGroups == 1);
					CHECK(monitor.active());
					expect(monitor, false, false);
					CHECK(f.polls == 1 && f.receives == 0 && f.mounts >= 0);
					CHECK(posix::fcntl(f.device, F_GETFD) == FD_CLOEXEC);
					CHECK(posix::fcntl(f.mounts, F_GETFD) == FD_CLOEXEC);
					CHECK((posix::fcntl(f.device, F_GETFL) & O_NONBLOCK) != 0);
				}
				CHECK(posix::fcntl(f.device, F_GETFD) == -1);
				CHECK(posix::fcntl(f.mounts, F_GETFD) == -1);
			}
		}

		/** @brief A rejected subscription leaves independent mount notifications available. */
		void unavailable() {
			Fixture f;
			Monitor disabled(false);
			CHECK(!disabled.active());
			expect(disabled, false, false);
			CHECK(f.polls == 0 && f.device == -1);
			for (bool deny : {true, false}) {
				f.denySocket = deny;
				f.denyBind = !deny;
				Monitor monitor(true);
				CHECK(!monitor.active());
				f.mountEvents = posix::kPOLLPRI;
				expect(monitor, false, true);
				CHECK(f.mounts >= 0 && f.boundDevice == -1);
				CHECK(deny ? f.device == -1 : f.device >= 0);
			}
			CHECK(posix::fcntl(f.device, F_GETFD) == -1);
		}

		/** @brief Only complete kernel sender addresses count. Oversized messages request recovery. */
		void sendersAndTruncation() {
			Fixture f;
			Monitor monitor(true);
			CHECK(monitor.active());
			f.sender = 42;
			f.send(usb);
			expect(monitor, false, false);
			f.sender = 0;
			f.shortSender = true;
			f.send(usb);
			expect(monitor, false, false);
			f.shortSender = false;
			f.send(std::string(8192, 'x'));
			expect(monitor, false, false);
			f.send(std::string(8193, 'x'));
			expect(monitor, true, false);
			expect(monitor, false, false);
		}

		/** @brief Coalesce mixed events and leave the 65th datagram for the following tick. */
		void boundedDrain() {
			Fixture f;
			Monitor monitor(true);
			CHECK(monitor.active());
			for (int i = 0; i < 64; ++i) {
				f.send(loop);
			}
			f.send(usb);
			expect(monitor, false, false);
			CHECK(f.receives == 64);
			expect(monitor, true, false);
			CHECK(f.receives == 66);
			f.send(loop);
			f.send(usb);
			f.send(loop);
			f.mountEvents = posix::kPOLLERR | posix::kPOLLPRI;
			expect(monitor, true, true);
			expect(monitor, false, false);
			CHECK(f.receives == 70);
		}

		/** @brief Transient faults preserve the subscription. Permanent failure closes only it. */
		void recovery() {
			Fixture f;
			Monitor monitor(true);
			CHECK(monitor.active());
			f.pollError = posix::kEINTR;
			expect(monitor, true, true);
			for (int error : {posix::kEAGAIN, posix::kEINTR, posix::kENOBUFS}) {
				f.deviceEvents = posix::kPOLLERR;
				f.receiveError = error;
				expect(monitor, error != posix::kEAGAIN, false);
				CHECK(monitor.active() && !f.receiveError);
				f.send(usb);
				expect(monitor, true, false);
			}
			f.deviceEvents = posix::kPOLLIN;
			f.receiveError = posix::kEIO;
			expect(monitor, true, false);
			CHECK(!monitor.active() && posix::fcntl(f.device, F_GETFD) == -1);
			f.mountEvents = posix::kPOLLPRI;
			expect(monitor, false, true);
		}

		/** @brief Feed real monitor results into the scheduler across loss and permanent failure. */
		void fallbackAfterLoss() {
			using namespace std::chrono_literals;
			using Schedule = WriteDeviceMonitor::RefreshSchedule;
			using Action = Schedule::Action;
			Fixture f;
			Monitor monitor(true);
			constexpr std::chrono::steady_clock::time_point start{};
			Schedule schedule(start, monitor.active());
			const auto tick = [&](auto elapsed) {
				const auto changes = monitor.changes();
				return schedule.tick(start + elapsed, changes, monitor.active(), true);
			};
			f.receiveError = posix::kENOBUFS;
			f.deviceEvents = posix::kPOLLERR;
			CHECK(tick(10ms) == Action::Discover && monitor.active());
			f.send(usb);
			CHECK(tick(20ms) == Action::Discover);
			f.receiveError = posix::kEIO;
			f.deviceEvents = posix::kPOLLIN;
			CHECK(tick(30ms) == Action::Discover && !monitor.active());
			CHECK(tick(329ms) == Action::None);
			CHECK(tick(330ms) == Action::Discover);
			CHECK(tick(630ms) == Action::Discover);
		}

		/** @brief A failed readiness check must not force discovery on every editor tick. */
		void pollFailure(int error) {
			Fixture f;
			Monitor monitor(true);
			CHECK(monitor.active());
			if (error == posix::kEINTR) {
				f.pollError = error;
				expect(monitor, true, true);
				CHECK(monitor.active());
			}
			f.pollError = error;
			expect(monitor, true, true);
			CHECK(!monitor.active() && posix::fcntl(f.device, F_GETFD) == -1);
			CHECK(f.mounts >= 0 && posix::fcntl(f.mounts, F_GETFD) == -1);
			const int polls = f.polls;
			expect(monitor, false, false);
			CHECK(f.polls == polls);
		}

		/** @brief Retire each descriptor independently and stop polling once both are gone. */
		void descriptorFailure(short failure) {
			Fixture f;
			Monitor monitor(true);
			CHECK(monitor.active());
			f.mountEvents = failure;
			expect(monitor, false, true);
			CHECK(f.mounts >= 0 && posix::fcntl(f.mounts, F_GETFD) == -1);
			f.send(usb);
			expect(monitor, true, false);
			CHECK(f.mounts == -1);
			f.deviceEvents = failure;
			expect(monitor, true, false);
			CHECK(!monitor.active() && posix::fcntl(f.device, F_GETFD) == -1);
			expect(monitor, false, false);
			CHECK(f.polls == 3);
		}
	} // namespace

	/** @brief Run the production monitor without a real hotplug or mount operation. */
	void monitorNotifications() {
		lifecycle();
		unavailable();
		sendersAndTruncation();
		boundedDrain();
		recovery();
		fallbackAfterLoss();
		pollFailure(posix::kEIO);
		pollFailure(posix::kEINTR);
		descriptorFailure(posix::kPOLLHUP);
		descriptorFailure(posix::kPOLLNVAL);
	}
} // namespace isocmd_tests
