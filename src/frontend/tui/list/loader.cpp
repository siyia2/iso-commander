// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file loader.cpp
 * @brief Loading of ISO, mounted image and conversion list entries.
 */

module isocmd.frontend.tui.list.loader;

import std;
import isocmd.backend.platform.posix;
import isocmd.backend.text.caches;
import isocmd.backend.search.images.cache;
import isocmd.backend.database.isoList;
import isocmd.backend.selection.state;
import isocmd.backend.infra.refreshState;
import isocmd.backend.database.storage;
import isocmd.backend.filter.engine;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.tui.selection.pending;
import isocmd.frontend.util.prompts.pause;
import isocmd.frontend.tui.list.print;
import isocmd.frontend.tui.list.view;
import isocmd.frontend.util.terminal.syncOutput;
import isocmd.frontend.util.display.themes;
import isocmd.backend.text.sort;
import isocmd.backend.config.display;

/**
 * Constants
 */

/**
 * @brief Base path where ISO files are mounted.
 */
const std::string MOUNTED_ISO_PATH = "/mnt/ISOs";

/**
 * ISO database view
 */

namespace {
	using Paths = std::vector<std::string>;

	/**
	 * @brief Replace and sort the database snapshot under the ISO list lock.
	 * Retain the previous paths only when matching a live filter against additions.
	 */
	void applyReloadedIsoList(Paths& fresh, IsoListViewState& view) {
		auto& files = isoListStore.mutableView();
		std::unordered_set<std::string> previous;
		if (view.isFiltered) {
			previous.reserve(files.size());
			previous.insert(files.begin(), files.end());
		} else {
			view.currentPage = view.originalPage;
		}
		files = std::move(fresh);
		sortFilesCaseInsensitive(files);
		refreshFilterKeepingResults(files, previous, activeFilter, view.filteredFiles, view.isFiltered);
	}

	/**
	 * @brief Reconcile selections against the current source before drawing.
	 * Mounted directories are independent of any database import in progress.
	 */
	void renderIsoView(const std::shared_ptr<RefreshState>& state, const Paths& source,
		bool mounted, bool changed) {
		auto& view = state->list;
		const bool importing = !mounted && state->workers.isImportRunning.load(std::memory_order_acquire);
		if (mounted && changed) {
			view.isoPending.invalidateDisplay();
		}
		if (!syncIsoPendingDisplay(view, importing, mounted ? 0 : isoListStore.revision()) && changed) {
			view.pendingIndices.clear();
			view.hasPendingSelection = false;
		}
		const PrintListContext context{view.pendingIndices, view.hasPendingSelection, view.currentPage, state};
		const auto& files = view.isFiltered ? view.filteredFiles : source;
		if (mounted) {
			printList(files, "MOUNTED_ISOS", "", context);
		} else {
			printList(files, "ISO_FILES", view.listSubtype, context);
		}
	}

	/**
	 * @brief Discard the displayed subset and its original index mapping together.
	 */
	void clearSubset(IsoListViewState& view) {
		activeFilter.reset();
		view.filteredFiles.clear();
		view.isFiltered = false;
	}

	/**
	 * @brief Renders an empty-database notice and blocks until the user acknowledges.
	 *
	 * Clears the scroll buffer, prints the empty-database prompt using the current
	 * list color theme, and delegates blocking/repaint handling to
	 * @c pressEnterToReturnWithRepaint.
	 *
	 * @note The lambda uses @c std::cout (not @c std::cerr) and emits via the
	 *       SyncOutput scope for atomic presentation with the repaint.
	 */
	void handleEmptyIsoDatabase() {
		auto render = [] {
			const PrintListTheme c = getListColors();
			SyncOutput sync;
			clearScrollBuffer();
			std::cout << c.num << "\nISO database is empty. Choose 'ImportISO' from the Main Menu."
			          << c.dir << "\n";
		};

		pressEnterToReturnWithRepaint(render);
	}
} // namespace

/**
 * @brief Read the database outside the list mutex and publish the snapshot under it.
 * Release the mutex before waiting for acknowledgment of an empty database.
 */
bool loadAndDisplayIso(const std::shared_ptr<RefreshState>& state) {
	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();
	const bool reload = isoListStore.consumeDirty();
	Paths fresh;
	if (reload) {
		loadFromDatabase(fresh);
	}

	{
		auto lock = isoListStore.lock();
		if (reload) {
			applyReloadedIsoList(fresh, state->list);
		}
		if (state->list.resetFilterAfterOperation) {
			clearSubset(state->list);
		}
		renderIsoView(state, isoListStore.view(), false, reload);
		if (!isoListStore.view().empty()) {
			return true;
		}
	}
	handleEmptyIsoDatabase();
	return false;
}

/**
 * Mounted ISOs view
 */

namespace {
	/**
	 * @brief Scans and case-insensitively sorts subdirectories under @c MOUNTED_ISO_PATH.
	 *
	 * Stops early if directory iteration encounters a filesystem error, matching
	 * @c std::filesystem::directory_iterator error-code handling.
	 *
	 * @return Sorted list of mounted ISO directory paths.
	 */
	std::vector<std::string> scanAndSortMountedIsoDirs() {
		std::vector<std::string> dirs;
		std::error_code ec;

		for (const auto& entry : std::filesystem::directory_iterator(MOUNTED_ISO_PATH, ec)) {
			if (ec) {
				break;
			}
			if (entry.is_directory()) {
				dirs.push_back(entry.path().string());
			}
		}

		sortFilesCaseInsensitive(dirs);
		return dirs;
	}

	/**
	 * @brief Refreshes the cached mounted ISO list when directory metadata changes.
	 *
	 * Compares @c st_mtime and @c st_nlink against the previous @c stat snapshot.
	 * If @c MOUNTED_ISO_PATH is missing or inaccessible, resets the cache and
	 * reports no directory list change.
	 *
	 * A rescan runs only when the metadata changed. The rescan result replaces
	 * the cache only when the new directory list actually differs in size or
	 * content, so a metadata-only change (e.g. an mtime bump from an unrelated
	 * write inside the directory) yields @c false and leaves the cache intact.
	 *
	 * @param[in,out] lastDirStat    Cached filesystem metadata for @c MOUNTED_ISO_PATH.
	 * @param[in,out] lastSortedDirs Cached sorted directory paths.
	 * @return @c true if @p lastSortedDirs was updated with new contents; @c false otherwise.
	 */
	bool refreshMountedIsoCache(posix::Stat& lastDirStat,
		std::vector<std::string>& lastSortedDirs) {
		posix::Stat currentDirStat{};
		if (posix::stat(MOUNTED_ISO_PATH.c_str(), &currentDirStat) != 0) {
			lastSortedDirs.clear();
			lastDirStat = {};
			return false;
		}

		const bool metaChanged = (currentDirStat.st_mtim.tv_sec != lastDirStat.st_mtim.tv_sec ||
			currentDirStat.st_nlink != lastDirStat.st_nlink);
		if (!metaChanged) {
			return false;
		}

		std::vector<std::string> newIsoDirs = scanAndSortMountedIsoDirs();
		lastDirStat = currentDirStat;

		if (newIsoDirs != lastSortedDirs) {
			lastSortedDirs = std::move(newIsoDirs);
			return true;
		}

		return false;
	}

	/**
	 * @brief Displays the empty-mount warning, waits for acknowledgment, and clears caches.
	 *
	 * Resolves the warning color once using the active theme and @c globalTheme,
	 * blocks on @ref pressEnterToReturnWithRepaint, and releases static and parse
	 * caches after the prompt returns.
	 *
	 * @note This path emits to @c std::cerr (contrast with handleEmptyIsoDatabase,
	 *       which uses @c std::cout). The "original" theme uses Yellow; other
	 *       themes use @c theme->warning.
	 *
	 * @param[in,out] lastSortedDirs Static cached directory list to swap-clear.
	 */
	void handleEmptyMountedIsos(std::vector<std::string>& lastSortedDirs) {
		const MainTheme* theme = getActiveTheme();
		const bool isOriginal = (globalTheme == "original");

		const std::string_view warnColor = isOriginal ? UI::Palette::Yellow : theme->warning;
		const std::string_view reset = UI::Palette::BoldReset;

		auto render = [&] {
			SyncOutput sync;
			clearScrollBuffer();
			std::cerr << "\n" << warnColor
			          << "No paths matching the '/mnt/ISOs/{isoDirName}' pattern found."
			          << reset << "\n";
		};

		pressEnterToReturnWithRepaint(render);

		std::vector<std::string>().swap(lastSortedDirs);
		GlobalCaches::cachedParsesForUmount.clear();
	}
} // namespace

/**
 * @brief Refresh the mounted-directory cache, retaining the current page on filter reset.
 */
bool loadAndDisplayMountedISOs(Paths& isoDirs, const std::shared_ptr<RefreshState>& state) {
	std::signal(posix::kSIGINT, posix::ignoreSignal());
	disable_ctrl_d();

	static posix::Stat lastDirStat{};
	static std::vector<std::string> lastSortedDirs;

	const bool dirsChanged = refreshMountedIsoCache(lastDirStat, lastSortedDirs);
	isoDirs = lastSortedDirs;

	if (isoDirs.empty()) {
		handleEmptyMountedIsos(lastSortedDirs);
		return false;
	}

	if (state->list.filteredFiles.size() == isoDirs.size() || state->list.resetFilterAfterOperation) {
		state->list.originalPage = state->list.currentPage;
		clearSubset(state->list);
	}
	renderIsoView(state, isoDirs, true, dirsChanged);
	return true;
}

/**
 * Cached image files view
 */

namespace {
	/** @brief Sort the authoritative image cache and synchronize the working view. */
	void sortCachedImageView(ImageCacheEntry& entry, Paths& files, bool isFiltered,
		SelectionViewState& selection) {
		std::lock_guard lock(entry.mutex);
		const bool namesOnly = displayConfig::toggleNamesOnly;
		if (entry.sortedNamesOnly != namesOnly) {
			entry.sortedNamesOnly.reset();
			sortFilesCaseInsensitive(entry.files);
			entry.sortedNamesOnly = namesOnly;
			selection.isoPending.invalidateDisplay();
			if (isFiltered) {
				refreshFilteredSourceIndices(entry.files, activeFilter, files);
			}
		}
		if (!isFiltered && files != entry.files) {
			files = entry.files;
			selection.isoPending.invalidateDisplay();
		}
	}
} // namespace

/**
 * @brief Restore the format cache only when unfiltered. A list-only request skips sorting.
 */
void loadAndDisplayImageFiles(Paths& files, const std::string& fileType, bool& needsSorting,
	bool isFiltered, bool list, const PrintListContext& context, SelectionViewState& selection) {
	const auto kind = ImageCacheStore::kindFor(fileType);
	auto* entry = kind ? &imageCaches.entry(*kind) : nullptr;
	// Discovery has joined before the UI reads the cache.
	if (entry && !isFiltered && !entry->files.empty() && files != entry->files) {
		if (list) {
			files = entry->files;
			selection.isoPending.invalidateDisplay();
		}
		needsSorting = true;
	}
	if (!list && needsSorting) {
		if (entry && !entry->files.empty()) {
			sortCachedImageView(*entry, files, isFiltered, selection);
		} else {
			selection.isoPending.invalidateDisplay();
			sortFilesCaseInsensitive(files);
		}
		needsSorting = false;
	}

	refreshPendingDisplay(selection, isFiltered && entry ? entry->files : files);
	printList(files, "IMAGE_FILES", "convert2iso", context);
}
