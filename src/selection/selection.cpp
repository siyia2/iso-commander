// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file selection.cpp
 * @brief Interactive selection loops and dispatch of requested operations.
 */

module isocmd.selection.selectEntry;

import std;
import isocmd.util.stringManipulation;
import isocmd.write2usb.ui.dispatch;
import isocmd.input.lineEditor.lineEditor;
import isocmd.infra.cancellation;
import isocmd.infra.isoList;
import isocmd.selection.selectionViewState;
import isocmd.infra.refreshState;
import isocmd.ui.display.listDisplayState;
import isocmd.database.databaseOps;
import isocmd.filter.backend.filterEngine;
import isocmd.filter.ui.filterPrompt;
import isocmd.input.terminalControl;
import isocmd.input.lineEditor.editorKeybindings;
import isocmd.input.lineEditor.promptCompletion;
import isocmd.selection.selectionGuards;
import isocmd.selection.pendingSelection;
import isocmd.proc.processCpMvRm;
import isocmd.proc.processMountUmount;
import isocmd.ui.display.listLoader;
import isocmd.ui.display.printList;
import isocmd.ui.interface.pagination;
import isocmd.ui.interface.pausePrompts;
import isocmd.util.scopeGuards;
import isocmd.ui.display.promptResize;
import isocmd.ui.cli.syncOutput;
import isocmd.ui.display.themes;
import isocmd.ops.opResults;
import isocmd.ui.info.verbose;
import isocmd.converters.shared.imageFormat;
import isocmd.infra.imageCacheStore;
import isocmd.proc.processConversions;

namespace {
	using namespace select_shared;
	using Paths = std::vector<std::string>;

	// The ISO list is owned by RefreshState. A conversion screen owns its view
	// independently, even when it borrows the same refresh notifications.

	struct ImageList : SelectionViewState {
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
		const std::vector<std::string>& sourceList = isUnmount ? isoDirs : isoListStore.view();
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
			std::unique_lock<std::mutex> lock(state->workers.importMutex);
			state->workers.importCV.wait(lock, [&] {
				return !state->workers.isImportRunning.load(std::memory_order_acquire);
			});
		}
		if (state->refresh.isAtISOList.load()) {
			state->refresh.pendingRefreshKind.store(PendingRefreshKind::IsoList);
		}
		state->refresh.filteringIndicator.store(false);

	}

	/** @brief Clear staged paths and their display markers for either list type. */
	void clearStagedSelection(SelectionViewState& view) {
		view.isoPending.paths.clear();
		view.pendingIndices.clear();
		view.hasPendingSelection = false;
	}

	/** @brief Resolve staged paths against the current source, pruning missing paths. */
	std::string resolveStagedSelection(SelectionViewState& view, const Paths& source) {
		return pending::joinTokens(
			pending::compressRuns(pending::resolveIndices(view.isoPending.paths, source, true)));
	}

	// Session dispatch is shared. Only ISO sessions borrow the database lock,
	// listen for background refresh, and publish their pending paths.
	class Selection {
		IsoList* isoList = nullptr;
		ImageList* imageList = nullptr;
		IsoListViewState* isoView = nullptr;
		const bool iso;
		const std::string& operation;
		SelectionViewState& v;
		const std::shared_ptr<RefreshState>& state;
		LineEditorKeybindingGuard keys;
		bool redraw = true, history = false;

		/**
		 * @brief Return the session's working vector for the current view.
		 */
		Paths& visible() {

			if (iso)
				return isoView->filteredFiles;
			else
				return imageList->files;

		}

		/**
		 * @brief Discard staged paths and clear the corresponding selection markers.
		 */
		void clearPending() {

			clearStagedSelection(v);

		}

		/**
		 * @brief Leave the filtered view and restore its pagination state.
		 */
		void resetFilter(bool escape) {

			if (!iso) {
				if (escape && imageList->cache)
					imageList->files = *imageList->cache;
				imageList->sort = false;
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

			if (iso) {
				const bool ok = isoList->unmount ? loadAndDisplayMountedISOs(isoList->dirs, state) : loadAndDisplayIso(state);
				if (ok && !repaint) isoView->resetFilterAfterOperation = false;
				return ok;
			} else {
				bool noSort = false;
				v.pendingIndices =
					pending::compressRuns(pending::resolveIndices(v.isoPending.paths, imageList->source(), false));
				v.hasPendingSelection = !v.pendingIndices.empty();
				const PrintListContext context{v.pendingIndices, v.hasPendingSelection, v.currentPage, state};
				loadAndDisplayImageFiles(imageList->files, imageList->key, repaint ? noSort : imageList->sort, v.isFiltered,
					imageList->list, context);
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
			if (iso) {
				history = false;
				if (!isoList->unmount) {
					removeNonExistentPathsFromDatabase(isoListStore.mutableView());
					state->refresh.isAtISOList.store(true);
				}
			}

		}

		/**
		 * @brief Attach the ISO refresh handling needed while the prompt is active.
		 */
		void watch()
		{

			if (isoList->unmount || !state->workers.isImportRunning.load()) return;
			bool expected = false;
			if (!state->workers.isWatcherRunning.compare_exchange_strong(expected, true)) return;
			std::thread([owner = state] {
				refreshListAfterAutoUpdate(owner);
				owner->workers.isWatcherRunning.store(false);
			}).detach();

		}

		/**
		 * @brief Handle a refresh request and report whether it consumed the input.
		 */
		bool refresh(const std::string& input)
		{

			if (input != "R" || isoList->unmount || isoListStore.view().empty() ||
				state->workers.isImportRunning.load())
				return false;
			std::erase_if(isoList->threads, [](std::thread& t) {
				if (!t.joinable()) return false;
				t.join();
				return true;
			});
			redraw = true;
			state->workers.isImportRunning.store(true);
			isoList->threads.emplace_back([owner = state] {
				backgroundDatabaseImport(owner);
				owner->workers.isWatcherRunning.store(false);
			});
			return true;

		}

		/**
		 * @brief Read a selection command while preserving the active view during resizing.
		 */
		EditorLine prompt() {

			const auto pt = getPromptTheme();
			setup_custom_keybindingsForSelect();
			if (iso) {
				if (isoList->unmount) {
					editorBindKeySequence("R", editorInsertKey);
					editorBindKeySequence("*", editorInsertKey);
				}
			} else
				editorBindKeySequence("R", editorInsertKey);
			std::string text(UI::Palette::PromptIndexGreen);
			appendText(text, {"IDX", pt.primary, " ↵ for \001", getOperationColor(operation), "\002",
			                  operation, pt.primary, ", ? for help: ", pt.reset});
			armPendingInputRestore();
			auto input = editLineWithResize(text, [this] { draw(true); });
			editorStartupHook = nullptr;
			return input;

		}

		/**
		 * @brief Return the number of entries available to the selection loop.
		 */
		std::size_t count() {

			if (iso) {
				auto lock = isoListStore.lock();
				return v.isFiltered ? isoView->filteredFiles.size() : v.isoPending.source->size();
			} else
				return imageList->files.size();

		}

		/**
		 * @brief Handle navigation and display commands for the current list.
		 */
		bool paginate(const std::string& input) {

			const auto size = count(), perPage = static_cast<std::size_t>(GlobalState::ITEMS_PER_PAGE);
			auto pages = perPage ? (size + perPage - 1) / perPage : 0;
			bool unused = false;
			bool* sort = &unused;
			if (!iso)
				sort = &imageList->sort;
			return processPaginationHelpAndDisplay(
				input, PaginationPosition{pages, v.currentPage}, v.isFiltered, redraw, operation, *sort,
				iso ? &state->refresh.isAtISOList : nullptr, visible(), state ? &state->refresh.filteringIndicator : nullptr);

		}

		/**
		 * @brief Apply a requested filter and update the active selection view.
		 */
		bool filter(const std::string& input) {

			if (!input.starts_with('/')) return false;
			// A conversion command beginning with '/' is consumed even if it
			// isn't the exact prompt command. ISO selection passes it on.
			auto lock = isoListStore.deferredLock();
			FilterPrompt ctx{{visible(), v.isFiltered, redraw, v.currentPage},
				{"IMAGE_FILES", "convert2iso", &v.pendingIndices, &v.hasPendingSelection, state},
				[this] { draw(true); }};
			if (iso) {
				if (state->workers.isImportRunning.load()) {
					state->refresh.filteringIndicator.store(true);
					redraw = true;
					return true;
				}
				if (input != "/") return false;
				lock.lock();
				ctx.commit.sourceOverride = v.isoPending.source;
				ctx.preview.listType = isoList->unmount ? "MOUNTED_ISOS" : "ISO_FILES";
				ctx.preview.listSubType = isoList->unmount ? "" : isoView->listSubtype;
			} else {
				ctx.commit.sourceOverride = imageList->cache ? imageList->cache : &imageList->files;
				ctx.sortAfterCommit = &imageList->sort;
			}
			if (input == "/") {
				history = true;
				runFilterPrompt(std::move(ctx));
			}
			if (iso) {
				lock.unlock();
				state->refresh.filteringIndicator.store(false);
			}
			keys.restore();
			return true;

		}

		/**
		 * @brief Record pending selections by path so sorting cannot change their targets.
		 */
		bool stage(const std::string& input) {

			if (input.find(';') == std::string::npos) return false;
			if (iso) {
				auto lock = isoListStore.lock();
				const auto& source = *v.isoPending.source;
				return pending::stagePending(input, v.isoPending.paths, v.hasPendingSelection, redraw,
					v.isFiltered ? isoView->filteredFiles : source, source);
			} else {
				pending::stagePending(input, v.isoPending.paths, v.hasPendingSelection, redraw, imageList->files,
					imageList->source());
				return true;
			}

		}

		/**
		 * @brief Map staged paths back to indices in the current source list.
		 */
		std::string resolve(const Paths& source) {

			return resolveStagedSelection(v, source);

		}

		/**
		 * @brief Execute a direct or staged ISO operation.
		 */
		void runIso(const std::string& input)
		{

			AtomicFlagGuard processing(state->refresh.isAtISOList, false), filtering(state->refresh.filteringIndicator, true);
			std::string batch;
			if (input == "P") {
				auto lock = isoListStore.lock();
				batch = resolve(*v.isoPending.source);
				if (batch.empty()) return clearPending();
			}
			processOperation(input == "P" ? batch : input, v.isFiltered, isoView->filteredFiles, isoList->dirs,
				operation, isoView->resetFilterAfterOperation, history, input == "P");
			clearPending();

		}

		/**
		 * @brief Convert the selected images and display any requested verbose results.
		 */
		void runImage(const std::string& input)
		{

			const bool staged = input == "P";
			const bool useCache = staged && v.isFiltered && imageList->cache;
			Paths snapshot;
			if (useCache)
				snapshot = *imageList->cache;
			auto& files = useCache ? snapshot : imageList->files;
			std::string batch;
			if (staged) {
				batch = resolve(files);
				if (batch.empty()) return clearPending();
			}
			bool verbose = false;
			processInputForConversions(staged ? batch : input, files, imageFormatForKey(imageList->key), verbose);
			auto restore = [&] {
				keys.restore();
				clearPending();
			};
			if (staged)
				restore();
			if (verbose)
				verbosePrint(operation, VerboseLayout::Conversion);
			if (!staged)
				restore();

		}

		/**
		 * @brief Interpret editing and selection commands and report whether to continue the loop.
		 */
		bool dispatch(const std::string& input) {

			if (input == "\x1b") {
				if (!iso)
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
				if (iso) {
					if (input.front() == 'R' && state->workers.isImportRunning.load()) {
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
			if (iso) {
				runIso(input);
				keys.restore();
			} else
				runImage(input);

		}

	public:
		/**
		 * @brief Bind the list and its session state and install selection-specific key bindings.
		 */
		Selection(IsoList& list, IsoListViewState& view, const std::shared_ptr<RefreshState>& state)
			: isoList(&list), isoView(&view), iso(true), operation(list.operation), v(view), state(state) {
			bindKeys();
		}

		Selection(ImageList& list, const std::shared_ptr<RefreshState>& state)
			: imageList(&list), iso(false), operation(list.operation), v(list), state(state) {
			bindKeys();
		}

	private:
		void bindKeys() {

			editorBindKey('\f', ignoreEditorKeybinding);
			editorBindKey('\t', ignoreEditorKeybinding);

		}

	public:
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
				if (iso)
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
	Selection session(list, state->list, state);
	state->list.filteredFiles.reserve(1000);
	state->list.isFiltered = state->list.hasPendingSelection = state->list.resetFilterAfterOperation = false;
	state->list.currentPage = state->list.originalPage = 0;
	state->list.pendingIndices.clear();
	state->list.listSubtype = operation == "mount" || operation == "write2usb" ? operation : "cp_mv_rm";
	pending::IsoPendingScope pendingScope(state->list.isoPending,
		list.unmount ? &dirs : &isoListStore.view());
	IsoListStateGuard guard(state->refresh.isAtISOList, state->refresh.filteringIndicator, [&] { return list.unmount; });
	session.run();

}

/**
 * @brief Open a conversion selection session for one image format.
 */
void selectForImageFiles(const std::string& fileType, Paths& files, bool& showList,
	std::shared_ptr<RefreshState> state) {

	ImageList list(fileType, files, showList);
	Selection(list, state).run();

}
