// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file selection.cpp
 * @brief Interactive selection loops and dispatch of requested operations.
 */

module isocmd.select.selectEntry;

import std;
import isocmd.util.stringManipulation;
import isocmd.write2usb.ui.dispatch;
import isocmd.input.lineEditor.lineEditor;
import isocmd.core.cancellation;
import isocmd.core.globalMutexes;
import isocmd.core.isoList;
import isocmd.core.sharedRefreshState;
import isocmd.settings.paginationState;
import isocmd.database.databaseOps;
import isocmd.filter.backend.filterState;
import isocmd.filter.ui.filterPrompt;
import isocmd.input.terminalControl;
import isocmd.input.lineEditor.promptCompletion;
import isocmd.select.selectShared;
import isocmd.select.pendingSelection;
import isocmd.proc.processCpMvRm;
import isocmd.proc.processMountUmount;
import isocmd.ui.display.listLoader;
import isocmd.ui.interface.pagination;
import isocmd.ui.cli.promptRow;
import isocmd.util.scopeGuards;
import isocmd.ui.display.lineEditorResize;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.display.themes;
import isocmd.ui.info.verbose;
import isocmd.converters.shared.imageFormat;
import isocmd.core.imageCacheStore;
import isocmd.proc.processConversions;

namespace {
	using namespace select_shared;
	using Paths = std::vector<std::string>;

	// The ISO list is owned by RefreshState. A conversion screen owns its view
	// independently, even when it borrows the same refresh notifications.
	struct ImageView {
		Paths pendingIndices;
		PendingIsoSelection isoPending;
		bool isFiltered = false, hasPendingSelection = false;
		std::size_t currentPage = 0, originalPage = 0;
	};

	struct ImageList : ImageView {
		const std::string& key;
		Paths& files;
		bool& list;
		const Paths* cache = nullptr;
		bool sort = true;
		std::string operation;

		/**
		 * @brief Bind the conversion list to its cache and format metadata.
		 */
		ImageList(const std::string& key, Paths& files, bool& list) : key(key), files(files), list(list) {

			if (auto kind = ImageCacheStore::kindFor(key))
				cache = &imageCaches.entry(*kind).files;
			if (auto info = imageInfoForKey(key))
				operation = info->operation;

		}

		/**
		 * @brief Return the unfiltered source used to resolve staged image paths.
		 */
		const Paths& source() const { return isFiltered && cache ? *cache : files; }
	};

	struct IsoList {
		const std::string& operation;
		Paths& dirs;
		std::vector<std::thread>& threads;
		bool unmount = operation == "umount";
	};

	/**
	 * @brief Route the active ISO selection to its operation and display the results.
	 */
	void processOperation(const std::string& inputString, bool& isFiltered,
		const std::vector<std::string>& filteredFiles, std::vector<std::string>& isoDirs,
		const std::string& operation, bool& resetFilterAfterOperation, bool& filterHistory,
		bool useSourceList) {

		clearScrollBuffer();
		bool verbose = false;

		const bool isUnmount = (operation == "umount");
		const std::vector<std::string>& sourceList = isUnmount ? isoDirs : GlobalState::globalIsoFileList;
		const std::vector<std::string>& activeList =
			(isFiltered && !useSourceList) ? filteredFiles : sourceList;

		if (operation == "mount" || isUnmount) {
			if (isUnmount)
				resetFilterAfterOperation = true;
			processInputForMountOrUmount(inputString, activeList, resetFilterAfterOperation, verbose,
				isUnmount);
		} else if (operation == "write2usb") {
			writeToUsb(inputString, activeList);
		} else {
			processInputForCpMvRm(inputString, activeList, operation, resetFilterAfterOperation,
				filterHistory, verbose);
		}

		handleSelectIsoFilesResults(operation, verbose, isFiltered, resetFilterAfterOperation);

	}

	/**
	 * @brief Wait for background import to finish before requesting a list refresh.
	 */
	void refreshListAfterAutoUpdate(const std::shared_ptr<RefreshState>& state) {

		{
			std::unique_lock<std::mutex> lock(state->importMutex);
			state->importCV.wait(lock, [&] {
				return !state->isImportRunning.load(std::memory_order_acquire);
			});
		}
		if (state->isAtISOList.load()) {
			state->pendingRefreshKind.store(PendingRefreshKind::IsoList);
		}
		state->filteringIndicator.store(false);

	}

	// Session dispatch is shared. Only ISO sessions borrow the database lock,
	// listen for background refresh, and publish their pending paths.
	template <class List> class Selection {
		static constexpr bool iso = std::is_same_v<List, IsoList>;
		using View = std::conditional_t<iso, RefreshState, ImageView>;
		List& list;
		View& v;
		const std::shared_ptr<RefreshState>& state;
		LineEditorKeybindingGuard keys;
		bool redraw = true, history = false;

		/**
		 * @brief Return the session's working vector for the current view.
		 */
		Paths& visible() {

			if constexpr (iso)
				return v.filteredFiles;
			else
				return list.files;

		}

		/**
		 * @brief Discard staged paths and clear the corresponding selection markers.
		 */
		void clearPending() {

			v.isoPending.paths.clear();
			v.pendingIndices.clear();
			v.hasPendingSelection = false;

		}

		/**
		 * @brief Leave the filtered view and restore its pagination state.
		 */
		void resetFilter(bool escape) {

			if constexpr (!iso) {
				if (escape && list.cache)
					list.files = *list.cache;
				list.sort = false;
			}
			v.isFiltered = false;
			activeFilter.reset();
			v.currentPage = v.originalPage;
			redraw = true;

		}

		/**
		 * @brief Render the active list and report whether selection can continue.
		 */
		bool draw(bool repaint) {

			if constexpr (iso) {
				bool& reset = v.resetFilterAfterOperation;
				const bool saved = reset;
				const bool ok =
					list.unmount ? loadAndDisplayMountedISOs(list.dirs, v.filteredFiles, v.isFiltered, reset,
				                       v.pendingIndices, v.hasPendingSelection,
				                       v.currentPage, v.originalPage, state)
				                 : loadAndDisplayIso(v.filteredFiles, v.isFiltered, v.listSubtype, reset,
				                       v.pendingIndices, v.hasPendingSelection, v.currentPage,
				                       v.originalPage, state);
				if (repaint)
					reset = saved;
				else if (ok)
					reset = false;
				return ok;
			} else {
				bool noSort = false;
				v.pendingIndices =
					pending::compressRuns(pending::resolveIndices(v.isoPending.paths, list.source(), false));
				v.hasPendingSelection = !v.pendingIndices.empty();
				loadAndDisplayImageFiles(list.files, list.key, repaint ? noSort : list.sort, v.isFiltered,
					list.list, v.pendingIndices, v.hasPendingSelection, v.currentPage,
					state);
				return true;
			}

		}

		/**
		 * @brief Prepare the editor and list state for the next command.
		 */
		void begin() {

			clearGlobalVerboseSets();
			enable_ctrl_d();
			setupSignalHandlerCancellations();
			GlobalState::g_operationCancelled.store(false);
			editorClearHistory();
			if (!v.isFiltered)
				v.originalPage = v.currentPage;
			if constexpr (iso) {
				history = false;
				if (!list.unmount) {
					removeNonExistentPathsFromDatabase(GlobalState::globalIsoFileList);
					v.isAtISOList.store(true);
				}
			}

		}

		/**
		 * @brief Attach the ISO refresh handling needed while the prompt is active.
		 */
		void watch()
			requires iso
		{

			if (list.unmount || !v.isImportRunning.load()) return;
			bool expected = false;
			if (!v.isWatcherRunning.compare_exchange_strong(expected, true)) return;
			std::thread([owner = state] {
				refreshListAfterAutoUpdate(owner);
				owner->isWatcherRunning.store(false);
			}).detach();

		}

		/**
		 * @brief Handle a refresh request and report whether it consumed the input.
		 */
		bool refresh(const std::string& input)
			requires iso
		{

			if (input != "R" || list.unmount || GlobalState::globalIsoFileList.empty() ||
				v.isImportRunning.load())
				return false;
			std::erase_if(list.threads, [](std::thread& t) {
				if (!t.joinable()) return false;
				t.join();
				return true;
			});
			redraw = true;
			v.isImportRunning.store(true);
			list.threads.emplace_back([owner = state] {
				backgroundDatabaseImport(owner);
				owner->isWatcherRunning.store(false);
			});
			return true;

		}

		/**
		 * @brief Read a selection command while preserving the active view during resizing.
		 */
		EditorLine prompt() {

			const auto pt = getPromptTheme();
			setup_custom_keybindingsForSelect();
			if constexpr (iso) {
				if (list.unmount) {
					editorBindKeySequence("R", editorInsertKey);
					editorBindKeySequence("*", editorInsertKey);
				}
			} else
				editorBindKeySequence("R", editorInsertKey);
			std::string text(UI::Palette::PromptIndexGreen);
			appendText(text, {"IDX", pt.primary, " ↵ for \001", getOperationColor(list.operation), "\002",
			                  list.operation, pt.primary, ", ? for help: ", pt.reset});
			armPendingInputRestore();
			auto input = editLineWithResize(text, [this] { draw(true); });
			editorStartupHook = nullptr;
			return input;

		}

		/**
		 * @brief Return the number of entries available to the selection loop.
		 */
		std::size_t count() {

			if constexpr (iso) {
				std::lock_guard lock(GlobalMutexes::isoListMutex);
				return v.isFiltered ? v.filteredFiles.size() : v.isoPending.source->size();
			} else
				return list.files.size();

		}

		/**
		 * @brief Handle navigation and display commands for the current list.
		 */
		bool paginate(const std::string& input) {

			const auto size = count(), perPage = static_cast<std::size_t>(GlobalState::ITEMS_PER_PAGE);
			auto pages = perPage ? (size + perPage - 1) / perPage : 0;
			bool unused = false;
			bool* sort = &unused;
			if constexpr (!iso)
				sort = &list.sort;
			return processPaginationHelpAndDisplay(
				input, PaginationPosition{pages, v.currentPage}, v.isFiltered, redraw, list.operation, *sort,
				iso ? &state->isAtISOList : nullptr, visible(), state ? &state->filteringIndicator : nullptr);

		}

		/**
		 * @brief Apply a requested filter and update the active selection view.
		 */
		bool filter(const std::string& input) {

			if (!input.starts_with('/')) return false;
			// A conversion command beginning with '/' is consumed even if it
			// isn't the exact prompt command. ISO selection passes it on.
			std::unique_lock lock(GlobalMutexes::isoListMutex, std::defer_lock);
			FilterPrompt ctx{{visible(), v.isFiltered, redraw, v.currentPage},
				{"IMAGE_FILES", "convert2iso", &v.pendingIndices, &v.hasPendingSelection, state},
				[this] { draw(true); }};
			if constexpr (iso) {
				if (v.isImportRunning.load()) {
					v.filteringIndicator.store(true);
					redraw = true;
					return true;
				}
				if (input != "/") return false;
				lock.lock();
				ctx.commit.sourceOverride = v.isoPending.source;
				ctx.preview.listType = list.unmount ? "MOUNTED_ISOS" : "ISO_FILES";
				ctx.preview.listSubType = list.unmount ? "" : v.listSubtype;
			} else {
				ctx.commit.sourceOverride = list.cache ? list.cache : &list.files;
				ctx.sortAfterCommit = &list.sort;
			}
			if (input == "/") {
				history = true;
				runFilterPrompt(std::move(ctx));
			}
			if constexpr (iso) {
				lock.unlock();
				v.filteringIndicator.store(false);
			}
			keys.restore();
			return true;

		}

		/**
		 * @brief Record pending selections by path so sorting cannot change their targets.
		 */
		bool stage(const std::string& input) {

			if (input.find(';') == std::string::npos) return false;
			if constexpr (iso) {
				std::lock_guard lock(GlobalMutexes::isoListMutex);
				const auto& source = *v.isoPending.source;
				return pending::stagePending(input, v.isoPending.paths, v.hasPendingSelection, redraw,
					v.isFiltered ? v.filteredFiles : source, source);
			} else {
				pending::stagePending(input, v.isoPending.paths, v.hasPendingSelection, redraw, list.files,
					list.source());
				return true;
			}

		}

		/**
		 * @brief Map staged paths back to indices in the current source list.
		 */
		std::string resolve(const Paths& source) {

			return pending::joinTokens(
				pending::compressRuns(pending::resolveIndices(v.isoPending.paths, source, true)));

		}

		/**
		 * @brief Execute a direct or staged ISO operation.
		 */
		void runIso(const std::string& input)
			requires iso
		{

			AtomicFlagGuard processing(v.isAtISOList, false), filtering(v.filteringIndicator, true);
			std::string batch;
			if (input == "P") {
				std::lock_guard lock(GlobalMutexes::isoListMutex);
				batch = resolve(*v.isoPending.source);
				if (batch.empty()) return clearPending();
			}
			processOperation(input == "P" ? batch : input, v.isFiltered, v.filteredFiles, list.dirs,
				list.operation, v.resetFilterAfterOperation, history, input == "P");
			clearPending();

		}

		/**
		 * @brief Convert the selected images and display any requested verbose results.
		 */
		void runImage(const std::string& input)
			requires(!iso)
		{

			const bool staged = input == "P";
			const bool useCache = staged && v.isFiltered && list.cache;
			Paths snapshot;
			if (useCache)
				snapshot = *list.cache;
			auto& files = useCache ? snapshot : list.files;
			std::string batch;
			if (staged) {
				batch = resolve(files);
				if (batch.empty()) return clearPending();
			}
			bool verbose = false;
			processInputForConversions(staged ? batch : input, files, imageFormatForKey(list.key), verbose);
			auto restore = [&] {
				keys.restore();
				clearPending();
			};
			if (staged)
				restore();
			if (verbose)
				verbosePrint(list.operation, VerboseLayout::Conversion);
			if (!staged)
				restore();

		}

		/**
		 * @brief Interpret editing and selection commands and report whether to continue the loop.
		 */
		bool dispatch(const std::string& input) {

			if (input == "\x1b") {
				if constexpr (!iso)
					clearScrollBuffer();
				if (!v.isFiltered) {
					v.currentPage = 0;
					return false;
				}
				resetFilter(true);
			} else if (input == "clr") {
				clearPending();
				redraw = true;
			} else if (input == "P" && v.isoPending.paths.empty()) {
				v.hasPendingSelection = redraw = false;
			} else if (input.empty() || input.front() == ';' || input.contains(";;")) {
				redraw = false;
			} else {
				if constexpr (iso) {
					if (input.front() == 'R' && v.isImportRunning.load()) {
						redraw = false;
						return true;
					}
					if (refresh(input)) return true;
				}
				submit(input);
			}
			return true;

		}

		/**
		 * @brief Route a submitted line through navigation, filtering and staging before execution.
		 */
		void submit(const std::string& input) {

			if (paginate(input) || filter(input) || stage(input)) return;
			redraw = true;
			if constexpr (iso) {
				runIso(input);
				keys.restore();
			} else
				runImage(input);

		}

	public:
		/**
		 * @brief Bind the list and its session state and install selection-specific key bindings.
		 */
		Selection(List& list, View& view, const std::shared_ptr<RefreshState>& state)
			: list(list), v(view), state(state) {

			editorBindKey('\f', ignoreEditorKeybinding);
			editorBindKey('\t', ignoreEditorKeybinding);

		}

		/**
		 * @brief Drive the selection prompt until the user exits or no entries remain.
		 */
		void run() {

			for (;;) {
				begin();
				SyncOutput frame;
				if (!redraw)
					rewindToPromptRow();
				else {
					if (!draw(false)) break;
					std::cout << "\n";
				}
				if constexpr (iso)
					watch();
				auto input = prompt();
				if (!input) {
					if (v.isFiltered)
						resetFilter(false);
					break;
				}
				if (!dispatch(*input)) break;
			}

		}
	};
}

/**
 * @brief Open a selection session for an ISO operation using shared refresh state.
 */
void selectForIsoFiles(const std::string& operation, std::vector<std::thread>& threads,
	std::shared_ptr<RefreshState> state) {

	static Paths dirs;
	dirs.reserve(1000);
	if (!state)
		state = std::make_shared<RefreshState>();
	IsoList list{operation, dirs, threads};
	Selection<IsoList> session(list, *state, state);
	state->filteredFiles.reserve(1000);
	state->isFiltered = state->hasPendingSelection = state->resetFilterAfterOperation = false;
	state->currentPage = state->originalPage = 0;
	state->pendingIndices.clear();
	state->listSubtype = operation == "mount" || operation == "write2usb" ? operation : "cp_mv_rm";
	pending::IsoPendingScope pendingScope(state->isoPending,
		list.unmount ? &dirs : &GlobalState::globalIsoFileList);
	IsoListStateGuard guard(state->isAtISOList, state->filteringIndicator, [&] { return list.unmount; });
	session.run();

}

/**
 * @brief Open a conversion selection session for one image format.
 */
void selectForImageFiles(const std::string& fileType, Paths& files, bool& showList,
	std::shared_ptr<RefreshState> state) {

	ImageList list(fileType, files, showList);
	Selection<ImageList>(list, list, state).run();

}
