// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file select.cpp
 * @brief Interactive selection loops and dispatch of requested operations.
 */

module isocmd.frontend.tui.selection.select;

import std;
import isocmd.backend.text.strings;
import isocmd.frontend.tui.write2usb.workflow;
import isocmd.frontend.util.editor.lineEditor;
import isocmd.backend.infra.cancellation;
import isocmd.backend.database.isoList;
import isocmd.backend.selection.state;
import isocmd.backend.infra.refreshState;
import isocmd.backend.config.display;
import isocmd.backend.database.bgImport;
import isocmd.backend.database.storage;
import isocmd.backend.filter.engine;
import isocmd.frontend.tui.filter.prompt;
import isocmd.frontend.util.terminal.control;
import isocmd.frontend.util.editor.bindings.hotkeys;
import isocmd.frontend.tui.selection.guards;
import isocmd.frontend.tui.selection.pending;
import isocmd.frontend.tui.ops.cpMvRm.workflow;
import isocmd.frontend.tui.ops.mount;
import isocmd.frontend.tui.list.loader;
import isocmd.frontend.tui.list.print;
import isocmd.frontend.tui.nav.pagination;
import isocmd.frontend.util.prompts.pause;
import isocmd.backend.infra.scopeGuards;
import isocmd.frontend.util.prompts.resize;
import isocmd.frontend.util.terminal.syncOutput;
import isocmd.frontend.util.display.themes;
import isocmd.backend.ops.shared.results;
import isocmd.frontend.util.output.verbose;
import isocmd.backend.converters.shared.imageFormat;
import isocmd.backend.search.images.cache;
import isocmd.frontend.tui.ops.convert;

namespace {
	using namespace select_shared;
	using Paths = std::vector<std::string>;

	/**
	 * The ISO list is owned by RefreshState. A conversion screen owns its view
	 * independently, even when it borrows the same refresh notifications.
	 */

	/** @brief Own conversion view state while borrowing the working list and format key. */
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
			if (auto kind = ImageCacheStore::kindFor(key)) {
				cache = &imageCaches.entry(*kind).files;
			}
			if (auto info = imageInfoForKey(key)) {
				operation = info->operation;
			}
		}

		/**
		 * @brief Return the unfiltered source used to resolve staged image paths.
		 */
		const Paths& source() const { return isFiltered && cache ? *cache : files; }
	};

	/** @brief Borrow the ISO operation, directory list and session threads for selection. */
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
		ScopedVerboseResults batchResults;
		bool verbose = false;

		const bool isUnmount = (operation == "umount");
		const std::vector<std::string>& sourceList = isUnmount ? isoDirs : isoListStore.view();
		const std::vector<std::string>& activeList =
			(isFiltered && !useSourceList) ? filteredFiles : sourceList;

		if (operation == "mount" || isUnmount) {
			if (isUnmount) {
				resetFilterAfterOperation = true;
			}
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
		auto& workers = state->workers;
		std::unique_lock lock(workers.importMutex);
		do {
			workers.importCV.wait(lock, [&] {
				return !workers.isImportRunning.load() || workers.stopImport.load();
			});
			// A new refresh during the visual delay reuses the same watcher.
			workers.importCV.wait_for(lock, std::chrono::milliseconds(500), [&] {
				return workers.stopImport.load() || workers.isImportRunning.load();
			});
		} while (workers.isImportRunning.load() && !workers.stopImport.load());
		workers.isWatcherRunning.store(false);
		if (workers.stopImport.load()) {
			return;
		}
		if (state->refresh.isAtISOList.load()) {
			state->refresh.pendingRefreshKind.store(PendingRefreshKind::IsoList);
		}
		state->refresh.filteringIndicator.store(false);
	}

	/**
	 * Session dispatch is shared. Only ISO sessions borrow the database lock,
	 * listen for background refresh, and publish their pending paths.
	 */
	template <class List> class Selection {
		static constexpr bool iso = std::is_same_v<List, IsoList>;
		using View = std::conditional_t<iso, IsoListViewState, SelectionViewState>;
		List& list;
		View& v;
		const std::shared_ptr<RefreshState>& state;
		LineEditorKeybindingGuard keys;
		bool redraw = true, history = false;

		/**
		 * @brief Return the session's working vector for the current view.
		 */
		Paths& visible() {
			if constexpr (iso) {
				return v.filteredFiles;
			} else {
				return list.files;
			}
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
				if (escape && list.cache) {
					list.files = *list.cache;
				}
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
				const bool ok = list.unmount ? loadAndDisplayMountedISOs(list.dirs, state) : loadAndDisplayIso(state);
				if (ok && !repaint) {
					v.resetFilterAfterOperation = false;
				}
				return ok;
			} else {
				if (list.files.empty()) {
					return false;
				}
				bool noSort = false;
				v.pendingIndices =
					pending::compressRuns(pending::resolveIndices(v.isoPending.paths, list.source(), false));
				v.hasPendingSelection = !v.pendingIndices.empty();
				const PrintListContext context{v.pendingIndices, v.hasPendingSelection, v.currentPage, state};
				loadAndDisplayImageFiles(list.files, list.key, repaint ? noSort : list.sort, v.isFiltered,
					list.list, context);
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
			if (!v.isFiltered) {
				v.originalPage = v.currentPage;
			}
			if constexpr (iso) {
				history = false;
				if (!list.unmount) {
					state->refresh.isAtISOList.store(true);
				}
			}
		}

		/**
		 * @brief Attach the ISO refresh handling needed while the prompt is active.
		 */
		void watch()
			requires iso {
			if (list.unmount || !state->workers.isImportRunning.load()) {
				return;
			}
			bool expected = false;
			if (!state->workers.isWatcherRunning.compare_exchange_strong(expected, true)) {
				return;
			}
			try {
				std::thread(refreshListAfterAutoUpdate, state).detach();
			} catch (...) {
				state->workers.isWatcherRunning.store(false);
				throw;
			}
		}

		/**
		 * @brief Handle a refresh request and report whether it consumed the input.
		 */
		bool refresh(const std::string& input)
			requires iso {
			if (input != "R" || list.unmount || isoListStore.view().empty() ||
				state->workers.isImportRunning.load()) {
				return false;
			}
			std::erase_if(list.threads, [](std::thread& t) {
				if (!t.joinable()) {
					return false;
				}
				t.join();
				return true;
			});
			redraw = true;
			{
				std::lock_guard lock(state->workers.importMutex);
				state->workers.isImportRunning.store(true);
			}
			state->workers.importCV.notify_all();
			try {
				// Arm the banner before even an empty import can publish completion.
				watch();
				list.threads.emplace_back(backgroundDatabaseImport, state);
			} catch (...) {
				{
					std::lock_guard lock(state->workers.importMutex);
					state->workers.isImportRunning.store(false);
				}
				state->workers.importCV.notify_all();
				throw;
			}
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
			} else {
				editorBindKeySequence("R", editorInsertKey);
			}
			std::string text(UI::Palette::PromptIndexGreen);
			appendText(text, {"IDX", pt.primary, " ↵ for \001", getOperationColor(list.operation), "\002",
			                  list.operation, pt.primary, ", ? for help: ", pt.reset});
			armPendingInputRestore();
			auto input = editLineWithResize(text, [this] { draw(true); });
			editorStartupHook = nullptr;
			if constexpr (iso) {
				// A refresh can end the editor with a partially typed command.
				if (!list.unmount && isoListStore.view().empty()) {
					return std::nullopt;
				}
			}
			return input;
		}

		/**
		 * @brief Return the number of entries available to the selection loop.
		 */
		std::size_t count() {
			if constexpr (iso) {
				auto lock = isoListStore.lock();
				return v.isFiltered ? v.filteredFiles.size() : v.isoPending.source->size();
			} else {
				return list.files.size();
			}
		}

		/**
		 * @brief Handle navigation and display commands for the current list.
		 */
		bool paginate(const std::string& input) {
			const auto size = count(), perPage = static_cast<std::size_t>(GlobalState::ITEMS_PER_PAGE);
			auto pages = perPage ? (size + perPage - 1) / perPage : 0;
			bool unused = false;
			bool* sort = &unused;
			if constexpr (!iso) {
				sort = &list.sort;
			}
			const bool handled = processPaginationHelpAndDisplay(
				input, PaginationPosition{pages, v.currentPage}, v.isFiltered, redraw, list.operation, *sort,
				iso ? &state->refresh.isAtISOList : nullptr, visible(), state ? &state->refresh.filteringIndicator : nullptr);
			if constexpr (iso) {
				// Consume only an ISO refresh queued while the editor was paused for Help.
				auto expected = PendingRefreshKind::IsoList;
				if (input == "?" && !list.unmount &&
					state->refresh.pendingRefreshKind.compare_exchange_strong(expected, PendingRefreshKind::None)) {
					removeNonExistentPathsFromDatabase();
				}
			}
			return handled;
		}

		/**
		 * @brief Apply a requested filter and update the active selection view.
		 */
		bool filter(const std::string& input) {
			if (!input.starts_with('/')) {
				return false;
			}
			// A conversion command beginning with '/' is consumed even if it
			// isn't the exact prompt command. ISO selection passes it on.
			auto lock = isoListStore.deferredLock();
			FilterPrompt ctx{{visible(), v.isFiltered, redraw, v.currentPage},
				{"IMAGE_FILES", "convert2iso", &v.pendingIndices, &v.hasPendingSelection, state},
				[this] { draw(true); }};
			if constexpr (iso) {
				if (state->workers.isImportRunning.load() || state->workers.isWatcherRunning.load()) {
					state->refresh.filteringIndicator.store(true);
					redraw = true;
					return true;
				}
				if (input != "/") {
					return false;
				}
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
				state->refresh.filteringIndicator.store(false);
			}
			keys.restore();
			return true;
		}

		/**
		 * @brief Record pending selections by path so sorting cannot change their targets.
		 */
		bool stage(const std::string& input) {
			if (input.find(';') == std::string::npos) {
				return false;
			}
			if constexpr (iso) {
				auto lock = isoListStore.lock();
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
			requires iso {
			AtomicFlagGuard processing(state->refresh.isAtISOList, false), filtering(state->refresh.filteringIndicator, true);
			std::string batch;
			if (input == "P") {
				auto lock = isoListStore.lock();
				batch = resolve(*v.isoPending.source);
				if (batch.empty()) {
					return clearPending();
				}
			}
			processOperation(input == "P" ? batch : input, v.isFiltered, v.filteredFiles, list.dirs,
				list.operation, v.resetFilterAfterOperation, history, input == "P");
			if (!list.unmount) {
				removeNonExistentPathsFromDatabase();
			}
			clearPending();
		}

		/** @brief Reconcile the working view after conversion workers remove cache entries. */
		void refreshImages()
			requires(!iso) {
			const auto& cache = *list.cache;
			if (v.isFiltered) {
				// Conversion only removes paths, so every survivor was already present.
				refreshFilterKeepingResults(cache, cache, activeFilter, list.files, v.isFiltered);
				if (!v.isFiltered) {
					v.currentPage = v.originalPage;
				}
			}
			if (!v.isFiltered) {
				list.files = cache;
			}
		}

		/**
		 * @brief Convert the selected images and display any requested verbose results.
		 */
		void runImage(const std::string& input)
			requires(!iso) {
			const bool staged = input == "P";
			const bool useCache = staged && v.isFiltered && list.cache;
			Paths snapshot;
			if (useCache) {
				snapshot = *list.cache;
			}
			auto& files = useCache ? snapshot : list.files;
			std::string batch;
			if (staged) {
				batch = resolve(files);
				if (batch.empty()) {
					return clearPending();
				}
			}
			ScopedVerboseResults batchResults;
			bool verbose = false;
			const auto cached = list.cache ? list.cache->size() : 0;
			processInputForConversions(staged ? batch : input, files, imageFormatForKey(list.key), verbose);
			if (list.cache && list.cache->size() != cached) {
				refreshImages();
			}
			auto restore = [&] {
				keys.restore();
				clearPending();
			};
			if (staged) {
				restore();
			}
			if (verbose) {
				verbosePrint(list.operation, VerboseLayout::Conversion);
			}
			if (!staged) {
				restore();
			}
		}

		/**
		 * @brief Interpret editing and selection commands and report whether to continue the loop.
		 */
		bool dispatch(const std::string& input) {
			if (input == "\x1b") {
				if constexpr (!iso) {
					clearScrollBuffer();
				}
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
					if (input.front() == 'R' && state->workers.isImportRunning.load()) {
						redraw = false;
						return true;
					}
					if (refresh(input)) {
						return true;
					}
				}
				submit(input);
			}
			return true;
		}

		/**
		 * @brief Route a submitted line through navigation, filtering and staging before execution.
		 */
		void submit(const std::string& input) {
			if (paginate(input) || filter(input) || stage(input)) {
				return;
			}
			redraw = true;
			if constexpr (iso) {
				runIso(input);
				keys.restore();
			} else {
				runImage(input);
			}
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
			if constexpr (iso) {
				if (!list.unmount) {
					removeNonExistentPathsFromDatabase();
				}
			}
			for (;;) {
				begin();
				if constexpr (iso) {
					// Observe completion before drawing consumes the database dirty flag.
					watch();
				}
				SyncOutput frame;
				if (!redraw) {
					rewindToPromptRow();
				} else {
					if (!draw(false)) {
						break;
					}
					std::cout << "\n";
				}
				auto input = prompt();
				if (!input) {
					if (v.isFiltered) {
						resetFilter(false);
					}
					break;
				}
				if (!dispatch(*input)) {
					break;
				}
			}
		}
	};
} // namespace

/**
 * @brief Open a selection session for an ISO operation using shared refresh state.
 */
void selectForIsoFiles(const std::string& operation, std::vector<std::thread>& threads,
	std::shared_ptr<RefreshState> state) {
	static Paths dirs;
	dirs.reserve(1000);
	if (!state) {
		state = std::make_shared<RefreshState>();
	}
	IsoList list{operation, dirs, threads};
	Selection<IsoList> session(list, state->list, state);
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
	Selection<ImageList>(list, list, state).run();
}
