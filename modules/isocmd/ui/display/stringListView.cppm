// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file stringListView.cppm
 * @brief Read-only access to strings displayed in a list.
 */

export module isocmd.ui.display.stringListView;

import std;

export {

	/**
	 * @brief Non-owning, zero-copy view over a std::vector<std::string>,
	 * optionally restricted (and reordered) by a subset of indices.
	 *
	 * No string is ever copied. The referenced vectors must outlive the view;
	 * consumers (e.g. printList) must not retain it past the call.
	 */
	class StringListView {
	public:
		// Implicit on purpose: existing printList(std::vector<std::string>, ...)
		// call sites keep compiling unchanged.
		/**
		 * @brief Borrow a list of strings with optional index-based projection.
		 */
		StringListView(const std::vector<std::string>& base) noexcept
			: base_(&base) {}

		/**
		 * @brief Borrow a list of strings with optional index-based projection.
		 */
		StringListView(const std::vector<std::string>& base,
			const std::vector<std::size_t>& subset) noexcept
			: base_(&base), subset_(&subset) {}

		/**
		 * @brief Return the number of entries exposed by the view.
		 */
		std::size_t size()  const noexcept { return subset_ ? subset_->size() : base_->size(); }

		/**
		 * @brief Report whether the projected list has any entries.
		 */
		bool   empty() const noexcept { return size() == 0; }

		/**
		 * @brief Return the source string corresponding to a visible index.
		 */
		const std::string& operator[](std::size_t i) const noexcept {

			return subset_ ? (*base_)[(*subset_)[i]] : (*base_)[i];

		}

	private:
		const std::vector<std::string>* base_;
		const std::vector<std::size_t>*      subset_ = nullptr;
	};

}
