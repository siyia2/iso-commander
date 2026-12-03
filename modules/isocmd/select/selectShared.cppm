// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.select.selectShared;

import std;

// C++ linkage keeps declarations compatible with definitions in the .cpp files.
export extern "C++" {

// Selection-specific scope guards and event-loop helpers shared by both screens.

// Scope guards restore terminal state, keybindings and UI flags on every exit path.

/**
 * @brief Installs selection keybindings and restores them automatically on exit.
 * Also clears pending prompt text so it cannot leak into another screen.
 * Call restore() after a sub-mode replaces the keybindings.
 */
class LineEditorKeybindingGuard {
public:
	LineEditorKeybindingGuard();
	~LineEditorKeybindingGuard();

	/// Re-establish custom keybindings after a sub-mode overrode them.
	void restore();

	LineEditorKeybindingGuard(const LineEditorKeybindingGuard&) = delete;
	LineEditorKeybindingGuard& operator=(const LineEditorKeybindingGuard&) = delete;
};

/**
 * @brief Restores the ISO-list flag on exit except during unmount.
 * The unmount check runs at destruction time. Always clear the filtering
 * indicator so the "Filtering locked during sync" message cannot remain stuck.
 */
class IsoListStateGuard {
public:
	IsoListStateGuard(std::atomic<bool>& isAtISOList,
	                   std::atomic<bool>& filteringIndicator,
	                   const std::function<bool()>& isUnmountCheck)
	    : isAtISOList_(isAtISOList),
	      filteringIndicator_(filteringIndicator),
	      wasAtList_(isAtISOList.load(std::memory_order_acquire)),
	      isUnmountCheck_(isUnmountCheck) {}

	~IsoListStateGuard();

	IsoListStateGuard(const IsoListStateGuard&) = delete;
	IsoListStateGuard& operator=(const IsoListStateGuard&) = delete;

private:
	std::atomic<bool>& isAtISOList_;
	std::atomic<bool>& filteringIndicator_;
	bool wasAtList_;
	std::function<bool()> isUnmountCheck_;
};

// ======================================================================
// Helpers shared by selectIso.cpp and selectImage.cpp
// ======================================================================
// Each .cpp brings these in with `using namespace select_shared;`.

namespace select_shared {

	// ─── Shared by both select screens ───────────────────────────────────────────
	//
	// Each screen's event loop is split into small steps that live in a session
	// class (iso_select::SelectSession, image_select::ImageSession). Each input
	// handler either declines the input (LoopAction::Proceed) or consumes it and
	// tells the loop what to do next (Continue / Break / Return). The handlers are
	// tried in a fixed order that is the same order as the original if-chain.
	namespace select_common {

		enum class LoopAction { Proceed, Continue, Break, Return };

		/// True for filter commands ("/...").
		bool isFilterCommand(const std::string& input);

	} // namespace select_common

} // namespace select_shared

} // extern "C++"
