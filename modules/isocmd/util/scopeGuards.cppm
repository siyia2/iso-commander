// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file scopeGuards.cppm
 * @brief Scoped cleanup of temporary application state and resources.
 */

export module isocmd.util.scopeGuards;

import std;

export {

	/**
	 * @brief Temporarily override a UI-thread scalar or callback and restore it on unwind.
	 */
	template <class T>
		requires std::is_scalar_v<T>
	class ScopedOverride {
		T& target;
		T saved;

	public:
		/**
		 * @brief Save the current scalar value and install its temporary replacement.
		 */
		ScopedOverride(T& value, std::type_identity_t<T> replacement)
			: target(value), saved(std::exchange(value, replacement)) {
		}

		/**
		 * @brief Restore the saved value when the override ends.
		 */
		~ScopedOverride() {
			target = saved;
		}

		/**
		 * @brief Disallow copy construction of this ScopedOverride instance.
		 */
		ScopedOverride(const ScopedOverride&) = delete;

		/**
		 * @brief Disallow copy assignment of this ScopedOverride instance.
		 */
		ScopedOverride& operator=(const ScopedOverride&) = delete;
	};

	/**
	 * @brief Temporarily sets a shared atomic flag.
	 * Restores its original value on scope exit, including when guards are nested.
	 * Call release() to keep the new value instead.
	 */
	class AtomicFlagGuard {
	public:
		/**
		 * @brief Save the shared flag and publish the temporary value.
		 */
		explicit AtomicFlagGuard(std::atomic<bool>& flag, bool activeValue = true)
			: flag_(flag),
			  restoreValue_(flag.load(std::memory_order_acquire)),
			  released_(false) {

			flag_.store(activeValue, std::memory_order_release);

		}

		/**
		 * @brief Restore the previous atomic flag value unless the guard was released.
		 */
		~AtomicFlagGuard() {

			if (!released_) {
				flag_.store(restoreValue_, std::memory_order_release);
			}

		}

		/**
		 * @brief Leave the flag at @p activeValue on destruction instead of restoring.
		 */
		void release() {

			released_ = true;

		}

		/**
		 * @brief Disallow copy construction of this AtomicFlagGuard instance.
		 */
		AtomicFlagGuard(const AtomicFlagGuard&) = delete;

		/**
		 * @brief Disallow copy assignment of this AtomicFlagGuard instance.
		 */
		AtomicFlagGuard& operator=(const AtomicFlagGuard&) = delete;

	private:
		std::atomic<bool>& flag_;
		bool restoreValue_;
		bool released_;
	};

}
