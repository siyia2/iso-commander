// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file livePreview.cppm
 * @brief Live filter preview and editor repaint callbacks.
 */

export module isocmd.frontend.tui.filter.livePreview;

import std;
import isocmd.backend.filter.engine;
import isocmd.backend.infra.refreshState;

export {
	/**
	 * @brief Optional live list rendering inputs; all referenced objects must remain
	 * valid until the preview guard restores the editor and releases the session.
	 */
	struct FilterPreviewContext {
		std::string listType{};
		std::string listSubType{};
		std::vector<std::string>* pendingIndices = nullptr;
		bool* hasPendingSelection = nullptr;
		std::shared_ptr<RefreshState> state = nullptr;
	};

	/**
	 * @brief Configures live-preview state for an interactive filter session.
	 *
	 * @param ctx Filter context supplying list-rendering configuration.
	 * @param previewSource Source list displayed by the preview.
	 * @param namesOnly Search basenames instead of full paths.
	 * @param unmountKey Search mount basenames without their final hash.
	 * @return Keys borrowed until the next configuration, source mutation or guard teardown.
	 */
	FilterProjection configureLivePreview(
		const FilterPreviewContext& ctx,
		const std::vector<std::string>& previewSource,
		bool namesOnly, bool unmountKey);

	/**
	 * @brief Repaints the live preview after a terminal resize when enabled.
	 *
	 * @return True if the live preview handled the repaint; otherwise false.
	 */
	bool repaintLivePreviewOnResizeIfConfigured();

	/**
	 * @brief Resets incremental matching and scrolling state before a prompt read.
	 */
	void resetLivePreviewIteration();

	/**
	 * @brief Marks the current live-preview session as inactive.
	 */
	void deactivateLivePreview();

	/**
	 * @brief Reports whether the live preview has repainted at least once.
	 *
	 * @return True if a preview frame has been rendered during the current
	 *         preview session; otherwise false.
	 */
	bool livePreviewWasRepainted();

	/**
	 * @brief Manages line editor hooks and keybindings for a live-preview session.
	 *
	 * Installs the preview redisplay hook and Page Up/Page Down bindings on
	 * construction, then restores the original line editor configuration and
	 * resets preview state on destruction.
	 */
	class LivePreviewLineEditorGuard {
	public:
		/**
		 * @brief Install the editor hooks and navigation bindings used by live filtering.
		 */
		LivePreviewLineEditorGuard();

		/**
		 * @brief Restore the editor callbacks and page bindings used before the preview.
		 */
		~LivePreviewLineEditorGuard();

		/**
		 * @brief Disallow copy construction of this LivePreviewLineEditorGuard instance.
		 */
		LivePreviewLineEditorGuard(const LivePreviewLineEditorGuard&) = delete;

		/**
		 * @brief Disallow copy assignment of this LivePreviewLineEditorGuard instance.
		 */
		LivePreviewLineEditorGuard& operator=(const LivePreviewLineEditorGuard&) = delete;
	};
}
