// SPDX-License-Identifier: GPL-3.0-or-later
#include <pthread.h>
#include "threadFaults.h"

namespace {
	thread_local isocmd_tests::ThreadFaultScope* active = nullptr;
	using Attr = const pthread_attr_t*;
}

namespace isocmd_tests {
	ThreadFaultScope::ThreadFaultScope(unsigned failure) : failAt(failure) {
		CHECK(!active);
		active = this;
	}
	ThreadFaultScope::~ThreadFaultScope() { active = nullptr; }
}

extern "C" {
	int __real_pthread_create(posix::pthread_t*, Attr, void*(*)(void*), void*);
	int __real_pthread_join(posix::pthread_t, void**);

	int __wrap_pthread_create(posix::pthread_t* thread, Attr attr, void*(*job)(void*), void* arg) {
		if (active && ++active->attempts == active->failAt) return posix::kEAGAIN;
		const int result = __real_pthread_create(thread, attr, job, arg);
		if (active && !result) ++active->started;
		return result;
	}

	int __wrap_pthread_join(posix::pthread_t thread, void** result) {
		const int error = __real_pthread_join(thread, result);
		if (active && !error) ++active->joined;
		return error;
	}
}
