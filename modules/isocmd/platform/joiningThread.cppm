// SPDX-License-Identifier: GPL-3.0-or-later

/** @file joiningThread.cppm
 *  @brief Owned helper thread for operations that report startup errors to the caller.
 */
export module isocmd.platform.joiningThread;

import std;
import isocmd.platform.posix;

export namespace posix {
	class JoiningThread {
		pthread_t thread{};
		bool running = false;

	public:
		JoiningThread() = default;
		JoiningThread(const JoiningThread&) = delete;
		JoiningThread& operator=(const JoiningThread&) = delete;
		~JoiningThread() { join(); }

		/// Return the POSIX error number on failure. Only the worker owns a submitted job.
		template<class F>
		int start(F job) {
			if (running) return kEBUSY;
			auto* data = new (std::nothrow) F(std::move(job));
			if (!data) return kENOMEM;
			const int error = pthread_create(&thread, nullptr, [](void* arg) -> void* {
				std::unique_ptr<F> work(static_cast<F*>(arg));
				(*work)();
				return nullptr;
			}, data);
			if (error) delete data;
			running = error == 0;
			return error;
		}

		/// Only the owner joins. A failed start leaves nothing to drain.
		void join() noexcept {
			if (!running) return;
			if (pthread_join(thread, nullptr) != 0) std::terminate();
			running = false;
		}
	};
}
