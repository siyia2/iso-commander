// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "testHarness.h"

namespace isocmd_tests {
	// Only intercept calls made by the owning test thread. Other workers and
	// unrelated library threads are not subject to the injected failure.
	struct ThreadFaultScope {
		unsigned failAt, attempts = 0, started = 0, joined = 0;
		explicit ThreadFaultScope(unsigned failAt = 0);
		~ThreadFaultScope();
		ThreadFaultScope(const ThreadFaultScope&) = delete;
		ThreadFaultScope& operator=(const ThreadFaultScope&) = delete;
	};
}
