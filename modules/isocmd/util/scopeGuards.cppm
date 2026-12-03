// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.util.scopeGuards;

import std;

export extern "C++" {

/**
 * @brief Temporarily sets a shared atomic flag.
 * Restores its original value on scope exit, including when guards are nested.
 * Call release() to keep the new value instead.
 */
class AtomicFlagGuard {
public:
	explicit AtomicFlagGuard(std::atomic<bool>& flag, bool activeValue = true)
	    : flag_(flag),
	      restoreValue_(flag.load(std::memory_order_acquire)),
	      released_(false) {

		flag_.store(activeValue, std::memory_order_release);

	}

	~AtomicFlagGuard() {

		if (!released_) {
			flag_.store(restoreValue_, std::memory_order_release);
		}

	}

	/// Leave the flag at @p activeValue on destruction instead of restoring.
	void release() {

		released_ = true;

	}

	AtomicFlagGuard(const AtomicFlagGuard&) = delete;
	AtomicFlagGuard& operator=(const AtomicFlagGuard&) = delete;

private:
	std::atomic<bool>& flag_;
	bool restoreValue_;
	bool released_;
};

} // extern "C++"
