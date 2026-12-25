# Architecture

This document is a developer's guide to the structure of ISO Commander (`isocmd`).
It explains where the major components live, how an operation travels through the
application, and which contracts should be preserved when modifying the code.
For installation and supported features, see the [README](README.md); for user-facing
commands and options, see the [manual](man/isocmd.1).

## 1. Design overview

ISO Commander is a terminal-first Linux application built as a single C++23
executable. It has an interactive, line-oriented interface and a non-interactive
command-line interface. Both use the same low-level operation implementations,
and share synchronous worker-group execution and batch result counters. Input
validation, scheduling policies and presentation remain specific to each interface.
There is no separate GUI, service, plugin runtime or converter subprocess per image.

```mermaid
flowchart TD
    Main[app/main.cpp] --> Menu[Interactive menus]
    Main --> CLI[cli/ CLI handlers]
    Menu --> Select[selection/ selection sessions]
    Menu --> SearchUI[tui/search/ prompts]
    SearchUI --> Search[search/backend/ discovery]
    Search --> Cache[ImageCacheStore]
    Select --> Proc[proc/ batch processing]
    Select --> USB[USB mapping and execution]
    Select --> Filter[filter/ list filtering]
    SearchUI --> DB[database/ persistence]
    Background[Background ISO import] --> Search
    Background --> DB
    Proc --> Batch[Shared batch execution]
    CLI --> Batch
    Batch --> Ops[ops/ operation backends]
    Proc --> Counts[Structured batch counters]
    CLI --> Counts
    Counts --> Results
    CLI --> USB
    Ops --> Conv[converters/ image extraction]
    Proc --> DB
    CLI --> DB
    USB --> Writer[Raw / Windows writer]
    Batch --> Pool[threadpool/ workers]
    USB --> Pool
    Proc --> Results[ui/ progress and results]
    CLI --> Results
    USB --> Results
```

This is a conceptual runtime map, not the complete C++ module import graph.
Shared state, terminal input, platform interfaces and utilities are used across
these paths; the code is organized by responsibility rather than strictly isolated
layers.

## 2. Source tree and modules

The public interfaces of project components are primarily in `modules/isocmd/`,
while their implementations are in `src/`. Module names follow their interface paths. The source tree has four top-level directories: `app/`, `cli/`, `tui/` and `common/`. The interface tree mirrors these responsibilities where interfaces exist; application startup has no dedicated interface. Shared subsystems live under `common/` and use the `isocmd.common.` module prefix. CLI and TUI modules do not import each other; shared modules import neither frontend. The application entry point may import both. Common terminal and editor primitives remain shared because CLI progress also uses them. For example, `isocmd.common.ops.mounts.mount` is declared in
[`modules/isocmd/common/ops/mounts/mount.cppm`](modules/isocmd/common/ops/mounts/mount.cppm) and implemented in
[`src/common/ops/mounts/mount.cpp`](src/common/ops/mounts/mount.cpp).

| Directory | Responsibility |
| --- | --- |
| [`modules/isocmd/`](modules/isocmd/) | Named C++ module interfaces, exported types, shared declarations and selected inline implementations. |
| [`src/app/`](src/app/) | Program startup, frontend dispatch, interactive lifecycle and shutdown. |
| [`src/cli/`](src/cli/) | CLI argument parsing, action dispatch, batch handlers and exit status. |
| [`src/tui/`](src/tui/) | Interactive menu, selection, prompts, settings editor and USB mapping. |
| [`src/common/`](src/common/) | Shared subsystems used by the frontends. |
| [`src/cli/ops/`](src/cli/ops/) | Command-specific automation handlers, with shared CLI logic in `shared/`. |
| [`src/tui/selection/`](src/tui/selection/) | Interactive ISO and image selection sessions, staged selections and list state. |
| [`src/tui/proc/`](src/tui/proc/) | Interactive batch scheduling, progress accounting and follow-up. |
| [`src/common/ops/`](src/common/ops/) | Shared operation results, mounting and unmounting (`mounts/`), file operations (`cpMvRm/`) and conversion dispatch (`conversion/`). |
| [`src/common/converters/`](src/common/converters/) | Format-specific native disk-image conversion implementations; shared decoder and sector extraction implementations reside in named modules. |
| [`src/common/search/`](src/common/search/) | Backend directory traversal, image discovery and image cache ownership (`backend/imageCacheStore.cpp`); interactive prompt controllers live in `tui/search/`. |
| [`src/common/database/`](src/common/database/) | Persistent ISO list, cleanup, imports and background refresh; the database module interfaces also own the in-memory ISO list. |
| [`src/common/filter/`](src/common/filter/) | Query parsing, matching and filtered list synchronization; preview lives in `tui/filter/`. |
| [`src/common/input/`](src/common/input/) | Shared native line editor, completion, signal and terminal handling. |
| [`src/common/ui/`](src/common/ui/) | Shared terminal presentation, themes, progress bars and verbose results. |
| [`src/common/ui/terminal/`](src/common/ui/terminal/) | Terminal dimensions, display text width and synchronized output. |
| [`src/common/ui/interaction/`](src/common/ui/interaction/) | Shared pause prompts; pagination lives in `tui/interaction/`. |
| [`src/common/write2usb/`](src/common/write2usb/) | Device discovery, USB execution, telemetry, raw and Windows writers; mapping lives in `tui/write2usb/`. |
| [`src/common/threadpool/`](src/common/threadpool/) | Reusable worker pool, task queue and completion machinery. |
| [`src/common/config/`](src/common/config/) | Configuration defaults, loading and validation; interactive settings live in `tui/config/`. |
| [`src/common/util/`](src/common/util/) | Natural sorting and string handling. |
| [`src/common/util/units/`](src/common/util/units/) | Shared decimal speed and binary size formatting. |
| [`src/common/infra/`](src/common/infra/) | Database and configuration paths, and thread-local string caches. |
| [`modules/isocmd/common/infra/`](modules/isocmd/common/infra/) | Shared paths, thread-local string caches, refresh state and cancellation. |
| [`src/common/platform/`](src/common/platform/) | Platform-specific ownership resolution. |
| [`modules/isocmd/common/platform/posix.cppm`](modules/isocmd/common/platform/posix.cppm) | Linux/POSIX types, constants and direct libc declarations. |
| [`modules/isocmd/common/platform/fileOwnership.cppm`](modules/isocmd/common/platform/fileOwnership.cppm) | Invoking user and group ownership resolution. |
| [`tests/`](tests/) | Native C++ regression tests and shell runners. |

### Module conventions

- Use `import std;` for the C++ standard library and import the project modules
  that supply the required declarations.
- Use `export module isocmd.…;` in each primary interface. Export public
  declarations individually or in an `export { … }` block. Keep inline and template
  definitions in the interface where needed. Separate implementation units
  declare `module isocmd.…;` and implicitly import that interface. Import
  the owning interface directly for shared types and functions. Avoid
  compatibility re-exports.
- Keep `main()` in an ordinary translation unit.
- Put system includes before the named module declaration in a global
  module fragment beginning with `module;`.
- Not every implementation file has a corresponding interface file. Related
  implementations can share a module interface, such as the conversion backends.
- Prefer the existing POSIX module for native Linux APIs. Its libc declarations
  preserve native ABI and allow test-only linker wrapping of system calls.
  Specialized library headers (e.g. libmount) remain in the relevant implementation.

The interactive batch interfaces are split into `conversionBatch`,
`cpMvRmBatch` and `mountBatch`; file-operation worker inputs and
execution are declared in `isocmd.common.ops.cpMvRm.engine`. The shared progress renderer has its
own `isocmd.common.ui.bar.progressBar` interface. The mount and conversion CLI handlers
share `collectInputs()` and its recursive directory scanner, `scanDirectory()`,
in [`src/cli/ops/shared/cmdExecution.cpp`](src/cli/ops/shared/cmdExecution.cpp).
Each handler supplies its own file acceptance predicate. The conversion CLI
optionally filters the collected canonical paths by selected filename extensions
before estimating output sizes, announcing the batch or scheduling workers.

The `c2iso` format flags are combinable and extension-specific, including
extensions that share a backend. They may appear in any order with `--silent`
and `-dN` before the first path. Without format flags, all supported extensions
remain eligible; CLI and interactive conversion accept the same extensions.

The search controller calls `finalizeDatabaseRefresh()` in
`isocmd.common.database.refresh` before rendering the report. Finalization
delegates persistence to `saveToDatabase()` in `isocmd.common.database.ops`.

## 3. Application lifecycle and execution paths

Start with [`src/app/main.cpp`](src/app/main.cpp). It initializes the locale and
loads configuration before deciding which mode to execute.

### Interactive mode

With no arguments, `main()` prepares caches, keybindings and signal handling,
acquires the interactive advisory lock (`/tmp/isocmd.lock`), optionally starts a
background database import and enters the main menu.

[`src/tui/menu.cpp`](src/tui/menu.cpp) routes the user to ISO management, legacy
image conversion, database refresh or settings. The shared selection loop in
`select.cpp` maintains the active list, filtering,
pagination and pending selections. It dispatches selected entries to the relevant
batch processor or the USB writer interface. The `isocmd.tui.selection.entryType` module
exports only the two selection entry points. List loading is owned by
`isocmd.tui.display.listLoader` (`src/tui/display/listLoader.cpp`); pagination,
operation input processing, USB dispatch and result reporting are imported
from their respective interfaces (`ui.interaction.pagination`,
`proc.conversionBatch`, `proc.cpMvRmBatch`, `proc.mountBatch`,
`write2usb.ui.dispatch` and `ui.info.verbose`).

### Non-interactive mode

`handleCliOps()` in
[`src/cli/automation.cpp`](src/cli/automation.cpp) parses arguments into
a module-private `ParsedArgs` with a single `CliAction` value and dispatches to `handleMount()`, `handleUmount()`,
`handleConvert()` or `handleWriteUsb()`. Their implementations are in the
corresponding `convert.cpp`, `mount.cpp`, `umount.cpp`, and `write.cpp` files in `src/cli/ops/`. CLI execution returns before interactive
menu initialization and does not acquire the interactive single-instance lock.

The CLI controls validation, silent mode and exit codes. The shared command
implementation in `src/cli/ops/shared/cmdExecution.cpp` collects mount and conversion
inputs and prints grouped summaries through `printSummary()`. Interactive
results use `verbosePrint()`. Both call `formatVerboseLine()` for individual
entries. After each handler validates its paths,
`executeMountBatch()` owns progress, scheduling and exit status for both mount
and unmount. Both CLI and interactive execution attempt to remove `/mnt/ISOs`
if it is empty after either operation.

`BatchProgress` owns the ordinary operation counters and joins the renderer
before their destruction. Both interfaces dispatch conversions through
`runConvertWorkers()` and use the format metadata in `imageFormat.cppm`.
Copy, move and delete are interactive operations, not CLI actions.

### Operation entry points

| Operation | Interactive entry point | Shared backend |
| --- | --- | --- |
| Mount / unmount | `processInputForMountOrUmount()` (`tui/proc/mountBatch.cpp`) | `mountIsoFiles()` / `unmountISO()` |
| Copy / move / delete | `processInputForCpMvRm()` (`tui/proc/cpMvRmBatch.cpp`) | `executeFileOperationChunk()` and `ops/cpMvRm/{cp,mv,rm}.cpp` |
| Convert to ISO | `processInputForConversions()` (`tui/proc/conversionBatch.cpp`) | `convertToISO()` |
| Write to USB | `writeToUsb()` (`tui/write2usb/workflow.cpp`) | `writeIsoToDevice()` |

The `src/tui/proc/` controllers generally resolve selection tokens, group or distribute
jobs, schedule workers, track completion and publish results. CLI handlers perform
analogous orchestration from filesystem paths rather than interactive list indices.

Mount, unmount and conversion controllers in both modes, as well as interactive
file operations, use [`isocmd.common.threadpool.workerGroup`](modules/isocmd/common/threadpool/workerGroup.cppm)
for synchronous worker submission and waiting. Worker partitioning, cancellation,
validation and reporting policies remain with the callers. USB execution retains
its separate lifetime and drain contracts.

[`isocmd.common.ops.opResults`](modules/isocmd/common/ops/opResults.cppm) provides
`OperationBatchResults`, which owns atomic byte and outcome counters, and
`OperationResultCounts`, a plain snapshot of successful, failed, skipped and
cancelled counts. Cancellation can be a subset of failures, as in conversion,
so the four counts need not sum to the batch size. Take the final snapshot
after workers finish. The module also owns `VerboseResultStore`,
`VerboseSets`, `BatchReporter`, synchronized result publication and monotonic
timing. `isocmd.common.ui.info.verbose` consumes these results for presentation.

Shared progress rendering receives a `ProgressBarContext` with owned display text
and borrowed counters/flags; the caller joins the renderer before those objects
expire. Interactive conversion dispatch reuses `ImageFormat`. Pagination
uses `PaginationPosition` for borrowed page indices. Lists and settings share
`navigatePage()` but handle page boundaries and invalid jumps independently.
Raw USB streaming groups
transfer geometry in `StreamGeometry`; Windows copying groups optional checksum,
write mode and cancellation inputs in `CopyOptions`. These are interface-only
groupings, not changes to transfer algorithms.

At shutdown the interactive application requests cancellation of background
work, joins outstanding threads and USB drain tasks, stops the static pool, restores terminal output
formatting and releases the lock. See `cleanupAndExit()` in `main.cpp`.

## 4. Discovery, database and list state

The persistent database is a newline-separated list of ISO paths, not a relational
database. Paths are derived from `HOME` and declared in
[`modules/isocmd/common/infra/paths.cppm`](modules/isocmd/common/infra/paths.cppm).

- Database: `~/.local/share/isocmd/database/iso_commander_database.txt`
- Configuration: `~/.config/isocmd/config`
- Scan-path history and filter history reside in the database directory.
  ImportISO and Convert2ISO searches persist entries in a single shared
  FolderPath history. Copy/move destination prompts load that history for
  recall without saving paths or edits. Explicit history clearing remains
  available. Existing entries are retained across upgrades.

[`src/tui/search/prompts.cpp`](src/tui/search/prompts.cpp) owns the shared folder prompt,
history, progress callbacks and scan errors for ISO imports and conversion searches.
Only ISO imports normalize roots and suppress nested directories at the prompt.
Conversion searches group paths in the image search backend.

[`src/common/database/ops.cpp`](src/common/database/ops.cpp)
loads, saves and removes stale database entries using locking and temporary-file
replacement. All database mutations hold an exclusive flock on a persistent
`iso_commander_database.txt.lock` sidecar across the full transaction, in addition
to the process-local mutex. The sidecar is never removed during normal operation;
readers retain their shared database-file locks. Writers acquire the process-local
mutex before the sidecar lock and any database-file lock. Conversion work runs
outside this transaction; only database mutations are serialized. All concurrent
writers must use this protocol. Database directory initialization accepts creation
by another process before acquiring the writer lock; filesystem errors abort
the registration.

`src/tui/search/specialCommands.cpp` owns ISO and disc-image search command dispatch, shared help and history
commands, statistics rendering, and image cache clearing/listing; ISO database
clearing is delegated to the persistence backend. `backgroundImport.cpp` handles optional automatic import from
stored FolderPaths, including those from conversion searches.

Interactive ISO discovery and background import share search-root normalization
before deduplication and directory grouping. Redundant separators and dot
components are removed; parent components are resolved without changing the
filesystem target. Explicit symlink roots retain their spelling. Saved history
retains the original entered spelling. Existing database entries are not rewritten.

ISO traversal (`isoTraversal.cpp`) and legacy-image scanning
(`imageDiscovery.cpp`) live in `src/common/search/backend/`; interactive search
controllers and the search editor guard live in `src/tui/search/`. The backend
interfaces are `isocmd.common.search.backend.isoTraversal` and
`isocmd.common.search.backend.imageDiscovery`. Both report raw progress, filesystem
errors and observed cancellation through optional `SearchCallbacks` defined in
`isocmd.common.search.backend.reporting`.

Interactive controllers own terminal input, signal setup and themed output;
background ISO import uses traversal without presentation callbacks. Callbacks
may run on worker threads, so callers serialize shared diagnostic sets and retain
captures until all tasks finish. Traversal workers publish regular-file counts in
100-file batches and flush remainders on exit. The shared `progress.cpp`
renderer runs on the calling UI thread. A coordinator launched with
`std::async(std::launch::async, operation)` waits for traversal workers.
The UI thread samples the atomic count on 16 ms timeouts, skips unchanged frames,
and uses the existing progress resize watcher to rebuild the caller prompt and
counter on dimension changes or resize notifications, including when the count
is unchanged. The counter is width-limited with autowrap disabled during its
write; the final frame is rebuilt after the coordinator joins. Exact totals remain
in the final reports.

Legacy-image discovery and cache selection use the canonical `ImageFormat`
enumeration and shared format-key lookup. Its lexical path normalization
preserves legacy path spelling. Explicit nested roots are deferred until an
ancestor traversal completes successfully and reaches them as real directories.
Uncovered roots (including symlink paths) are scanned explicitly; failed
traversals conservatively retry deferred roots unless cancelled.
Conversion dispatch uses the shared
`ImageFormat` type and the same supported extensions in CLI and interactive discovery.

[`isocmd.common.search.backend.imageCacheStore`](modules/isocmd/common/search/backend/imageCacheStore.cppm) owns
`ImageCacheStore`, with eight typed cache entries, each containing a file vector
and its mutex. `kindFor()` maps search modes to cache kinds. Consumers import
`search.backend.imageCacheStore` directly and access the corresponding entry through
`imageCaches.entry(kind)` on the UI thread after workers join, or while holding the
entry mutex.

Parallel discovery takes one immutable `lookupSnapshot()` before
submitting directory tasks and shares it by const reference until all submitted
tasks finish, including on submission failure. The cache mutex is not held during
traversal. Conversion cleanup uses `erasePath()`; both operations lock the owning
entry when accessing the live cache. Worker result sets transfer nodes
into the discovered-path set after all workers join, without copying unique path
strings. The live cache is merged only if cancellation has not been requested
at the commit boundary; cancelled discoveries are discarded while existing cache
entries and processed-file counts are preserved. Empty discovery results skip
rebuilding the live-cache lookup set; nonempty results still deduplicate under
the entry mutex. ISO and legacy-image traversal match filename extensions using
non-owning views of native Linux paths.

`IsoListStore` in
`isocmd.common.database.isoList` owns the in-memory ISO list and its mutex.
`VerboseResultStore` in `isocmd.common.ops.opResults` owns the result mutex.
`isocmd.common.ui.info.verbose` reads the published results for display.

New conversion outputs and
existing regular ISO destinations are passed back to the batch controller for
database import. Interactive and CLI conversion and interactive copy/move pass
collected paths directly to `saveToDatabase()` in one batch, without serializing
paths through a delimiter. Copy/move also registers existing regular destination
files reported as `ISOalrExists (use -o)`, including batches with no successful
transfers. Conflict reporting, counters and overwrite protection are unchanged;
registration does not imply a successful transfer or matching file contents.

`isoListStore` (an `IsoListStore`) is the in-memory ISO list. `RefreshState` carries
`RefreshCoordination`, `IsoListViewState` and `WorkerCoordination` by value.
The three groups separate access responsibilities without changing session lifetime:

| State group | Responsibility |
| --- | --- |
| `RefreshCoordination` | Atomic redraw requests, suppression, screen flags and filtering indicator. |
| `IsoListViewState` | Editor-thread-owned filtering, selection and pagination. |
| `WorkerCoordination` | Import and watcher lifecycle, cancellation, completion notification and output synchronization. |

[`isocmd.common.selection.state`](modules/isocmd/common/selection/state.cppm)
defines the editor-owned `PendingIsoSelection`, `SelectionViewState` and
`IsoListViewState` types. ISO and conversion views share the `SelectionViewState`
definition but own independent instances of it. List reload helpers borrow `IsoListViewState`,
pending-selection synchronization borrows `SelectionViewState`, and import
traversal helpers borrow `WorkerCoordination`. Background tasks retain the
parent session when their lifetime requires shared ownership. The output mutex
serializes import completion publication with list rendering's import-banner
check.
The interactive entry point owns a shared `RefreshState` and passes it through
menus, selectors and workers. Deferred redraw requests and their suppression,
active-screen flags and the filtering indicator are session-owned atomics;
workers retain the session and never access the terminal. `RefreshHookScope`
binds the native editor's function-pointer callback to the active session on
the editor thread, restoring the previous binding on exit. The staged paths
and their borrowed source list are reset by a selection scope guard. Preview
rendering uses a per-call unpaginated option and does not temporarily change
the configured page size or the committed filter. Process-wide settings,
cache invalidation and cancellation remain shared intentionally.

Process-wide state is assigned to responsibility-specific modules rather than a
miscellaneous UI state module:

| State | Owning module |
| --- | --- |
| `IsoListStore::dirty_` | `isocmd.common.database.isoList` |
| `isNonInteractive` | `isocmd.common.infra.execMode` |
| `ITEMS_PER_PAGE` | `isocmd.common.config.display` |
| `lockFileDescriptor` | `isocmd.common.infra.instanceLockState` |

These variables retain their process-wide storage duration, initial values and
existing synchronization contracts.

The selection and filter code preserves the relationship between the displayed list
and the underlying paths as lists are refreshed or reordered. Staged selections
must not silently change targets when displayed indices change.

The `isocmd.tui.selection.pending` module owns path staging, index resolution,
range compression and ISO pending-display projection (`pending.cpp`).
The `isocmd.tui.selection.guards` module (`guards.cppm` and
`guards.cpp`) contains selection-specific scope guards. Both ordinary
tokenization and pending selection use
`isocmd.tui.input.parsing.indices` for strict positive indices and inclusive ranges;
ordinary tokenization retains its diagnostic categories, while pending selection
handles the caret suffix and silently ignores invalid tokens. Generic atomic
flag restoration lives in `isocmd.common.util.scopeGuards`, and both selection and
filter prompts use `isocmd.common.ui.interaction.pausePrompts` to rewind onto the fixed prompt row.
The filter prompt does not depend on selection-specific helpers.

Natural sorting lives in `src/common/util/naturalSort.cpp`. Mount-point component parsing lives in `src/common/ops/mounts/records.cpp`. Image selection compares unfiltered working lists against the backing cache
and sorts the working list and cache independently when sorting is requested. Filtering has separate
interfaces for backend and interactive responsibilities:

| Module (`isocmd.common.filter.…`) | Responsibility |
| --- | --- |
| `backend.filterQuery` | Query grammar, matching, subset matching and borrowed path projections; no display state. |
| `backend.filterEngine` | Committed filter, original source indices, list commit and synchronization across refreshes (`filterEngine.cpp` and `filterSync.cpp`). |
| `tui.filter.filterPrompt` | One shared filter prompt, history, display-mode selection and preview orchestration. |
| `tui.filter.filterPreview` | Live preview, incremental matching, editor hooks and preview lifetime. |

The prompt passes the chosen path projection explicitly to both the commit
backend and preview. The matcher and committed-state backend do not import
interactive modules. Live preview does not modify the committed filter; a
non-trivial Enter submission replaces it. No-match and all-match submissions
retain the existing view. A preview window borrows the source strings and any
matching indices through `StringListView`. Both must remain stable until rendering
finishes. On database refresh, the backend retains displayed paths, tests only
new candidates and collects matches in source order. Filename-only toggles reorder
committed matches in the sorted source order and rebuild their indices without
reapplying the query. Keep filtering independent
of destructive operation logic.

## 5. Mounting and filesystem operations

[`src/common/ops/mounts/mount.cpp`](src/common/ops/mounts/mount.cpp) detects supported image layouts, determines
filesystem/mount parameters, checks existing mounts and performs the actual mount
using libmount. Mount targets are created under `/mnt/ISOs/`, with a deterministic
path-derived suffix to distinguish identical filenames. `ops/mounts/umount.cpp` handles
unmounting and mount-directory cleanup.

[`src/common/ops/cpMvRm/engine.cpp`](src/common/ops/cpMvRm/engine.cpp) contains common dispatch and verbose result reporting.
A `Transfer` tracks one source across destinations, including whether a
multi-destination move still needs to remove the source after copying.
Before dispatch, destination identity is checked without following its final symlink.
The source entry itself (including directory aliases) and a symlink source’s
referent are rejected as `SameFile`. Distinct destination symlinks may be
replaced with `-o`; distinct hardlinks may be replaced by an independent copy.
Moves onto hardlinks remain rejected to avoid a successful no-op rename.
Before worker dispatch, selected source entries and their symlink referents are
snapshotted using resolved directory paths. Transfers cannot overwrite another
selected source, even with `-o` or through a directory alias (`SelectedSource`).
Transfer destination prompting, validation and deletion confirmation live in `src/tui/ops/cpMvRm/prompt.cpp`
(`isocmd.tui.ops.cpMvRm.prompt`); reusable editor scope guards live in
`src/tui/input/lineEditor/guards.cpp` (`isocmd.tui.input.lineEditor.guards`). The actual copy, move
and removal implementations are separated into `cp.cpp`, `mv.cpp` and `rm.cpp`
within `src/common/ops/cpMvRm/`. Their common module interface is
`isocmd.common.ops.cpMvRm.engine`.
The transfer backend, file operation prompt and conversion dispatcher import
[`isocmd.common.platform.fileOwnership`](modules/isocmd/common/platform/fileOwnership.cppm) directly. Its
`invokingOwner()` resolves the numeric user and group. Each caller retains
responsibility for applying them.

Copies and move fallbacks create a unique sibling named
`.isocmd-copy-v3-<digits>.part` with `O_EXCL`. Creation, recovery checks, publication
and cleanup use names relative to an `O_PATH` directory descriptor so the
temporary name does not need to fit in the full destination path.
Each batch tracks destination
directories by device and inode in `FileOperationProgress::recovery`. Only the
first buffered transfer per directory scans for abandoned partials. The mutex
protects the directory set only. No directory lock is taken, and the scan
checks cancellation between entries. Standalone copies have their own scan.

After acquiring a nonblocking exclusive file lock, the writer sets the
`user.isocmd.copy-v3` extended attribute to the temporary name and inode.
Recovery requires the matching marker, a regular file owned by the effective
user with a single link, and a nonblocking exclusive lock. It rechecks the
marker under lock and verifies the directory entry before unlinking it.
The writer removes the marker before closing and publishing the file.
Unmarked files, including v2 partials, are never reclaimed by the scan.

If locking or marking is unavailable, copying still works. Cancellation and
ordinary errors still trigger cleanup. A forced exit can leave an unmarked
partial requiring manual cleanup, including if interrupted before marking or
between marker removal and publication. A later batch can reclaim marked
partials left by a killed worker.
Only a complete, successfully closed file may be renamed to its destination.
Cancellation and errors must not be reported as successful copies. Use filesystem paths rather than string
concatenation when constructing destination paths.

Mount, unmount and USB writing require root privileges. Ordinary ISO discovery,
conversion and permitted file operations do not inherently require root.

## 6. Conversion pipeline

[`isocmd.common.ops.conversion.convert`](modules/isocmd/common/ops/conversion/convert.cppm) exports the common
conversion interface, including `convertToISO()`, `ConversionBatchData`,
and `runConvertWorkers()`. The dispatcher and size estimator import
[`isocmd.common.converters.api`](modules/isocmd/common/converters/api.cppm) for six backend
entry points and five format-specific size estimators. The `ImageFormat` enumeration
is exported by [`isocmd.common.converters.shared.imageFormat`](modules/isocmd/common/converters/shared/imageFormat.cppm)
and imported by the conversion interface.
[`src/common/ops/conversion/convert.cpp`](src/common/ops/conversion/convert.cpp) implements batch dispatch, input
validation, output naming, existing-destination checks, outcome reporting and
incomplete-output cleanup after failed or cancelled conversions where applicable.
Both controllers build a list of `ConversionTask` values, each pairing a path
with its backend. The interactive controller uses the selected format. The CLI
groups inputs by backend. Both pass their worker count to `runConvertWorkers()`.
Workers claim indices from a shared atomic counter and continue claiming after
a stop request so the dispatcher can account for cancelled items. Once workers
finish, the controller imports new and existing regular ISO paths in one batch.

| **Input formats** | **Backend implementation** |
| ----------------- | -------------------------- |
| BIN / IMG (raw data, not textual descriptors) | [`ccd2iso.cpp`](src/common/converters/ccd2iso.cpp) |
| MDF | [`mdf2iso.cpp`](src/common/converters/mdf2iso.cpp) |
| NRG | [`nrg2iso.cpp`](src/common/converters/nrg2iso.cpp) |
| DAA / GBI | [`daa2iso.cpp`](src/common/converters/daa2iso.cpp) |
| UIF | [`uif2iso.cpp`](src/common/converters/uif2iso.cpp) |
| B5I / BWI | [`b5i2iso.cpp`](src/common/converters/b5i2iso.cpp) |
| CDI | [`cdi2iso.cpp`](src/common/converters/cdi2iso.cpp) |
| PDI | [`pdi2iso.cpp`](src/common/converters/pdi2iso.cpp) |

The CCD, NRG, UIF, B5I, CDI and PDI backends implement `isocmd.common.converters.api` in separate files. DAA and MDF own their entry points and format-specific types.
The CCD backend also imports `isocmd.common.converters.ccd2iso` for format-specific types.
BIN/IMG conversion requires at least one complete 2,352-byte Mode 1 or Mode 2
sector. A leading end marker or a short first sector fails before output creation.
After valid data, an end marker stops conversion and an incomplete trailing sector
is ignored.

CCD and MDF process up to 64 sectors per batch. Both advance progress by the
number of payload bytes written after each successful write. If a CCD batch
read fails with EIO, extraction retries one sector at a time for the rest of
the image. A complete end marker makes errors in later data irrelevant.

The dispatcher and size estimator import the following interfaces directly.

- [`isocmd.common.converters.mdf2iso`](modules/isocmd/common/converters/mdf2iso.cppm) exports `convertMdfToIso()`.
- [`isocmd.common.converters.daa2iso`](modules/isocmd/common/converters/daa2iso.cppm) exports `convertDaaToIso()` for both DAA and GBI.

Two named modules in `modules/isocmd/common/converters/decoding/` contain reusable decoding implementations:

- [`legacySector.cppm`](modules/isocmd/common/converters/decoding/legacySector.cppm)
  provides common sector layout and filesystem validation, output-size estimation
  and cancellation-aware extraction for B5I/BWI, CDI and PDI. Each conversion
  reads up to 64 sectors at a time into one reusable allocation (at most 281 KiB).
  Cooked sectors pass through directly. Raw sectors retain individual sync and
  Mode 1 checks before copying payloads into a separate region. Progress counts bytes written,
  including the valid prefix before a malformed sector. Short reads and invalid
  sectors fail conversion and trigger output cleanup. Format-specific detection
  remains in each backend. The module imports `std` and
  `isocmd.common.infra.cancellation`.
- [`decompression.cppm`](modules/isocmd/common/converters/decoding/decompression.cppm)
  provides caller-owned DEFLATE and LZMA decoder state, zlib decoding and x86 BCJ
  decoding. The decoder implementations reside in the module, with private helpers
  unexported. It imports only `std`. DAA/GBI and UIF independently consume this
  module; neither backend imports the other. Container parsing, framing and
  vendor-specific processing remain in the respective backends.

UIF reuses LZMA decoder storage across data blocks and resets the decoder for
each independent stream. Stored and zero-filled blocks share a per-image
streaming buffer that grows to at most 1 MiB. For zlib streams, the shared
decoder computes Adler-32 over the decoded bytes, reducing both sums modulo
65,521 after each batch of up to 5,552 bytes.

Output names retain the source extension as a suffix (e.g. `disc.nrg` becomes
`disc_nrg.iso`), allowing differently formatted images with the same basename to
coexist. Successful paths are collected from the dispatcher, not rediscovered
by scanning entire source directories. The output mutex protects the collection of importable
paths. The destination check and file creation are separate operations.
Callers must avoid concurrent conversions to the same target, even within
one process.

[`src/common/converters/shared/sizeEstimation.cpp`](src/common/converters/shared/sizeEstimation.cpp) selects format-specific
size estimators for progress accounting. NRG, UIF, B5I/BWI, CDI and PDI expose
estimators from their backends; BIN/IMG, MDF and DAA/GBI use estimators in
`sizeEstimation.cpp`. Its separate module accepts one format or an explicit set of
formats. Shared byte formatting lives in `src/common/util/units/sizeFormatting.cpp`,
and sysfs device size queries live in `discovery.cpp`.

Conversion targets ISO filesystem data, not preservation of every proprietary
container feature, audio track or emulator-specific metadata. Keep backend
validation, byte accounting and output-size estimates consistent; the dedicated
converter tests exercise these contracts. See the [manual](man/isocmd.1) for supported
layouts and limitations, and the [README](README.md) for upstream
attribution. All converter ports and shared converter modules are distributed
under GPL-3.0-or-later; upstream notices and the Zlib/public-domain status of
embedded decompression components are preserved.

## 7. USB writer

The USB writer is a distinct subsystem with shared entry points for the interactive
and CLI modes. Device validation and mapping precede destructive writes.

```mermaid
flowchart TD
    TUI[Interactive device mapping] --> Execute[Write execution]
    CLI[w2usb CLI] -->|Visible| Execute
    CLI -->|Silent| Silent[performSilent]
    Execute --> Submit[submitWriteTasks]
    Silent --> Submit
    Submit --> Entry[writeIsoToDevice]
    Entry --> Detect{Windows media?}
    Detect -->|No| Raw[Raw sector writer]
    Detect -->|Yes| Win[Windows writer]
    Raw --> Flush[Flush written data]
    Win --> Layout[Partition / format / mount]
    Layout --> Copy[Windows copy engine]
    Copy --> Flush
    Flush --> Verify{Verification requested?}
    Verify -->|Yes| CRC[CRC-64 readback]
    Verify -->|No| Done[Successful completion]
    CRC -->|Match| Done
    CRC -->|Mismatch or error| Fail[Failure / cancellation]
```

The diagram shows the successful write path and optional verification, not every
validation, failure or cancellation branch. Silent CLI writes use `performSilent()`. Both silent and visible
writes use `buildProgressRows()` and `submitWriteTasks()` in `ui/dispatch.cpp`.

### Main components

- `device/discovery.cpp`: Linux sysfs device discovery and mounted-device checks. Enumeration reads the removable attribute once for ordinary device nodes, resolves the device node and sysfs ancestry, and falls back to full validation for unexpected aliases. Independent target validation retains its full checks. Mount-table readers extract the source field using string views, copying only sources retained in a batch snapshot.
- `device/pairValidation.cpp`: mapping validation, capacity checks and device status labels. Status labels can use a caller-supplied mount-source snapshot; mounted status takes priority over busy status.
- `tui/write2usb/monitor.cpp`: nonblocking netlink and mount-table readiness checks.
  Each check drains up to 64 messages. The filter accepts block add, remove
  and change events with a numeric USB bus component in `DEVPATH`. Discovery
  still checks removable status and device eligibility. Lost or oversized
  messages request a rescan.
- `tui/write2usb/mapping.cpp`: mapping input, confirmation and final target validation.
  The production prompt subscribes before discovery. Its 100 ms editor hook
  checks both descriptors in one nonblocking poll. `RefreshSchedule` in
  `tui/write2usb/monitor.cppm` uses the result and the steady clock to choose
  between discovery, a status update and no work. Relevant events trigger
  discovery, with a one-second rescan deadline reset after each scan.
  Without a device socket or with injected discovery, the interval is 300 ms.
  Mount notifications refresh status independently. Nonempty lists also
  refresh status after 300 ms, with the deadline reset on every scan or
  status refresh. These intervals depend on the editor servicing its hook.
  Each nonempty render shares one mount snapshot and checks busy state per row.
  Path or available `diskseq` changes rebuild metadata. Without `diskseq`,
  identity falls back to the device path. Live refresh preserves input and
  repaints only changed frames. It stops during confirmation and error prompts.
  After confirmation the selected targets are checked for identity, capacity
  and model changes. Validation repeats with fresh sizes and one mount snapshot.
  The first failure rejects the batch. Unrelated device changes do not invalidate
  a selection. The final check does not bind the opened device to a generation.
- `tui/write2usb/workflow.cpp`: interactive selection and confirmation orchestration.
- `ui/dispatch.cpp`: task submission, batch synchronization and cancellation/draining.
- `ui/screen.cpp`: per-device progress rows, screen repaint and resize handling.
- `ui/truncate.cpp`: ISO filename truncation with extension preservation and a minimum stem length.
- `hybrid/writer.cpp`: common `writeIsoToDevice()` entry point and raw ISO streaming. The source ISO is opened with `O_RDONLY | O_CLOEXEC`. The raw destination is opened with `O_DIRECT | O_EXCL | O_CLOEXEC`; a conflicting block-device claim causes opening to fail. The descriptor and exclusive claim are retained through writing and optional verification and released by the descriptor guard. Windows media are dispatched before this open and retain their separate multi-stage access lifecycle. Exclusive claiming does not verify device generation or prevent physical removal.
- `windows/writer.cpp`: Windows media classification, partitioning, formatting,
  mount lifecycle, copy orchestration and verification. Signature wiping opens the
  target with `O_RDWR | O_EXCL | O_CLOEXEC` and fails before wiping if the
  exclusive claim cannot be acquired. The probe and descriptor are released
  before partitioning with `parted`; the claim does not span the entire Windows
  writing workflow.
- `windows/engine.cpp`: actual file and directory copy engine, buffered
  and direct I/O, alignment, short-write recovery and exact-length finalization.
- `isoDetection.cpp`: ISO 9660 and UDF descriptor checks and Windows media detection.
- `util/checksum.cpp`: shared checksum verification; aligned I/O buffers are implemented in the `util/alignedBuffer.cppm` module interface.
- `state/`: USB task state, transfer telemetry and asynchronous drain management.
- `tui/write2usb/guards.cpp`: terminal state guards.

### Module interfaces

Under `modules/isocmd/common/write2usb/` and `modules/isocmd/tui/write2usb/`, the public interfaces are organized by
responsibility:

- `hybrid/writer.cppm`: common writer entry point.
- `util/alignedBuffer.cppm` and `util/checksum.cppm`: aligned I/O and checksum verification.
- `state/draining.cppm` and `state/telemetry.cppm`: drain lifecycle and transfer telemetry.
- `tui/write2usb/guards.cppm`: terminal state guards.
- `isoDetection.cppm`: ISO format detection.
- `windows/`: Windows writer and writer engine.
- `device/discovery.cppm`: device discovery and device information.
- `tui/write2usb/monitor.cppm`: USB block event filtering and mount change notifications.
- `device/pairValidation.cppm`: mapping and device validation, including status-label overloads for standalone checks and shared mount snapshots.
- `state/task.cppm`: USB task identity, settings, progress state and batch
  synchronization and cancellation contracts.
- `ui/screen.cppm`: progress screen interface and lifecycle.
- `ui/truncate.cppm`: USB filename shortening.
- `ui/dispatch.cppm`: Shared USB batch execution; interactive entry point is in `tui/write2usb/workflow.cppm`.
- `tui/write2usb/mapping.cppm`: device mapping, confirmation and final target revalidation through `collectDeviceMappings()`.

Module names follow these paths (for example,
`isocmd.common.write2usb.device.discovery` and `isocmd.common.write2usb.device.pairValidation`).
Each implementation unit implicitly imports its own primary interface through
its module declaration. The raw and Windows writers both use
`isocmd.common.write2usb.util.alignedBuffer` for chunk I/O. It tracks the high-water
mark across short-write retries. The raw writer seeks back to the start of
the chunk on an unaligned retry. Windows file copies use positional writes.

### Raw and Windows write paths

The initial image check reads descriptor headers starting at sector 16
and ending no later than sector 23. Windows detection additionally requires
an accepted descriptor at sector 16 itself. It looks for both `boot.wim`
and `bootmgr` within the first 8 MiB using case-insensitive Shift-And matching
in ASCII and both UTF-16 byte orders. A valid image that misses this heuristic
takes the raw write path. These checks do not establish bootability.

The raw writer alternates between two sector-aligned buffers (nominally
4 MiB each). Semaphores hand each slot from the reader to the writer and
back after the direct write and optional checksum update. Shutdown wakes a
reader waiting for space before joining it, then signals and joins the monitor.
`IsoStreamer::shutdownThreads()` is idempotent for calls from the owning thread,
preventing repeated semaphore releases and promise fulfillment. The writer pads the final sector when
needed with zeros, bounds reads to the captured logical source size even if the
source grows, and flushes the device before success. Boot compatibility is inherited
from the source image.

Windows installation media is handled by the dedicated Windows writer: GPT,
FAT32 ESP (1–1025 MiB) and NTFS data partition (1025 MiB to end). Supported
FAT-only Windows media (such as supported Windows PE images) uses a single FAT32
partition. The presence of `sources/install.wim` or `sources/install.esd` in the
mounted source selects the two-partition layout. In that layout, `efi/`, `boot/`
and `sources/boot.wim` go to the ESP; other entries go to NTFS. Windows writes default to buffered I/O, with a
configurable direct-I/O mode. Partitioning/formatting uses external system tools;
mounting and filesystem flushing are handled by the writer. For NTFS, the
writer checks for the `ntfs` kernel module, tries to load it if absent and
then tries `ntfs3` if `ntfs` remains absent. A mount failure with the selected
driver ends the operation without retrying the other driver.

Optional CRC-64/ECMA-182 verification is implemented in `util/checksum.cpp`.
The checksum folds complete 64-byte blocks across four independent 128-bit
lanes, merges them and reduces the result once per complete-block run.
Remaining words and bytes use carry-less multiplication and polynomial reduction.
The implementation is single-threaded per update and requires an x86-64 CPU
with PCLMULQDQ and SSSE3 support; there is no software fallback.
Raw verification checks the written sector range, including final padding;
Windows verification checks copied files after flushing and read-only remounting.
`writeCompleted` means the write and final flush succeeded; `completed` also
requires successful verification when requested. Write speed excludes readback.

## 8. Concurrency, cancellation and resource ownership

[`modules/isocmd/common/threadpool/threadpool.cppm`](modules/isocmd/common/threadpool/threadpool.cppm)
and [`src/common/threadpool/threadpool.cpp`](src/common/threadpool/threadpool.cpp) define the
reusable `ThreadPool` and shared static pool. The separate `isocmd.common.threadpool.threadCaps` module owns worker concurrency limits. `enqueue()` returns the future of a
`std::packaged_task`. Queue nodes store a `MoveOnlyTask` wrapping
`std::move_only_function<void()>`.

Each lock-free queue owns reusable hazard pointer slots. A queue operation
borrows one slot to protect the current node and its successor. Each slot
keeps its own retired nodes until a scan finds them unprotected or the
queue is destroyed after all workers join.

### Pool lifecycle and synchronization invariants

| Concern | Contract |
| --- | --- |
| Submission | Concurrent producers may submit while the pool is running. Link the queue node before publishing its pending credit. |
| Claim | A single CAS transfers one pending credit to active without changing the stop bit. Credits are aggregate, not tied to particular nodes. |
| Completion | Release the active credit after invocation; notify idle waiters on the transition to zero pending and active credits. |
| Idle | A snapshot, not a barrier against future submissions. Never wait for global idle from a pool worker. |
| Shutdown | Owner serializes shutdown, stops and joins producers first, then joins workers and abandons queued jobs. Abandoned futures report `broken_promise`. No submission after shutdown. |
| Queue reclamation | Hazard publication, root validation, unlink and reclamation scans use sequential consistency. Do not weaken these operations independently. Slot ownership protects retired lists; slots remain linked until teardown. |
| Borrowed data | Declare `WorkerGroup` after captured state; keep the pool alive through group destruction. Do not wait on same-pool work from a worker if progress depends on available workers. |

Thread creation failure stops and joins any workers already created before
propagating the exception. Shutdown is sequentially idempotent, not a concurrent
operation. These contracts avoid adding locks to the normal submission path.

### Operation scheduling and shared state

The combined thread cap limits the size of the shared pool. Operation-specific
settings in `src/common/config/setup.cpp` guide scheduling. Interactive
controllers can submit more jobs than the configured operation cap. For example,
interactive conversion submits at least two jobs, mount batches use chunks
of at most 100 entries, and copy or move batches keep each duplicate filename
group together. CLI conversion uses the minimum of the task count, conversion
cap and pool size, without the interactive two-job minimum.
USB streaming, progress rendering and background imports also use dedicated threads.

Declare each `WorkerGroup<Result>` after the state its workers borrow. Destruction and
`wait()` wait for outstanding jobs without propagating worker exceptions.
`collect()` retrieves results in submission order and propagates errors.

Ordinary list sorts share one worker limit in either display mode. Before each sort or merge
round, the caller reserves available slots. Workers claim chunks dynamically
and the caller releases the slots after the group drains, including on errors.
For filename-only toggles, `src/tui/display/resort.cpp` starts one coordinator
thread per nonempty cache (the ISO list and up to eight image caches). Each
coordinator locks its cache and submits sort and merge jobs to the shared pool.
The sort setting influences chunk size, but these jobs bypass the ordinary
sort slot limit. The caller joins the coordinators before repainting.
Database cleanup and both filter projections share the contiguous partitioner in `processChunks()`.

The USB writer shares task submission and progress initialization across
silent and visible runs. Silent runs retain argument order and wait for every
job. Visible runs sort indices by natural filename order, then by device
path and original position. They construct rows in that order before submitting
tasks. Row addresses stay fixed while workers or drain threads use them.

Important shared-state contracts:

- Ordinary operation cancellation uses `GlobalState::g_operationCancelled`.
  `observeCancellation()` records whether an individual operation actually saw
  the stop request. Distinguish cancellation from failure, skip and success.
- `VerboseResultStore` in `ops.opResults` owns shared results and their mutex;
  `IsoListStore` in `database.isoList` owns the ISO list and its mutex.
  ISO list views retain stable vector identity for pending selections; borrowed
  mutable access is restricted by the existing lock or quiescent-phase contract.
  Result publication uses the existing batched locking; result views are read
  after workers finish. `ConfigCache` owns the cached path and values together,
  with read-only views and explicit updates on the settings thread.
  Image cache mutexes belong to their corresponding `ImageCacheStore` entries.
  `RefreshState` coordinates background refreshes through atomic state,
  the import condition variable and shared ownership. Completion publication holds
  both `importMutex` (wait predicate) and `printMutex` (render coordination);
  exit publishes the monitor stop under `importMutex` and notifies waiters.
  The import coordinator alone publishes actual completion. Exit joins background
  producers and USB drain coordinators before stopping the shared pool.
  Each traversal group joins
  before the next group starts or the import publishes its result.
  Editor callback bindings are confined to the editor thread.
- Visible USB batches use a latched `std::stop_source` in `WriteSync` and
  a `std::stop_token` in each `ProgressInfo` row. Silent batches pass no
  `WriteSync`, leaving the row tokens empty. The global cancellation flag
  remains available in both modes. Identity and settings are initialized
  before dispatch; workers update atomic telemetry. Active rows must not move.
- USB cancellation may return control to the UI before all workers finish.
  Keep their progress and synchronization objects alive through shared ownership
  and the drain manager (`state/draining.cpp`). Never capture short-lived
  stack references in tasks that can outlive their caller.
- Preserve scope-bound cleanup for descriptors, mounts, allocated buffers,
  threads, keybindings and terminal settings. A stop request is not proof
  that cleanup has already finished.

## 9. Terminal input and presentation

The native editor (`src/common/input/lineEditor/`) and its module interfaces
(`modules/isocmd/common/input/lineEditor/`) supply `editLine()` via
`isocmd.common.input.lineEditor.lineEditor`. It returns an optional string, distinguishing a
submitted empty line from EOF. The editor owns per-prompt text/cursor state;
application controllers install context-specific hooks and bindings, including
through `isocmd.common.input.lineEditor.inputHandling`. These hooks
are UI-thread-owned and guards restore them on exit. See the detailed
[native editor architecture](src/common/input/lineEditor/README.md).

`isocmd.common.ui.terminal.resizeChannel` owns the signal notification pipes. Each screen type
has a distinct handler so nested screens can forward resize notifications.
List, pause and ordinary editor prompts reuse their respective descriptors. Pause preserves its own signal
mask and interruptible wait. The USB relay uses a blocking reader and separate
notification bytes for cancellation and resizing.

The `keybindings` module owns hotkeys, binding registration and pending
text restoration. The `completion` module owns candidates, completion
pagination and repainting. It binds Tab and Ctrl+L for completion prompts
and asks `keybindings` to prepare retained text. The search prompt
guard in `src/tui/search/prompts.cpp` restores the previous editor state.

The generic UI in `src/common/ui/` handles shared output, themes, terminal
resizing, synchronized output, operation progress and verbose results. The USB
writer has specialized rendering and telemetry because each device has an
independent progress row and verification phase. Elapsed-time measurements,
including transfer rates and stall detection, use `std::chrono::steady_clock`
to avoid wall-clock jumps. Both renderers use
`isocmd.common.util.units.speedFormatting` (`src/common/util/units/speedFormatting.cpp`) for one-decimal transfer rates: kB/s below
0.1 MB/s, GB/s above 999 MB/s, and MB/s otherwise, with decimal (1000-based)
scaling. Internal telemetry remains in MiB/s. File sizes, device capacities and
database usage use `isocmd.common.util.units.sizeFormatting` (`src/common/util/units/sizeFormatting.cpp`) for binary (1024-based) units.
Ordinary sizes and device capacities scale automatically from B through EiB
with two decimal places and a space before the unit. Database capacities show exact B below 1024 bytes
and rounded KiB otherwise, without decimals and with a space before the unit. Processed/total sizes and database usage use a spaced slash separator (` / `). Capacity checks remain byte-based.
USB speeds are right-aligned using the widest combined status and speed field in each frame, with a minimum
of one separating space. Shared UTF-8 code-point counting,
ANSI CSI width measurement, clipping and list-row fitting live in
`isocmd.common.ui.terminal.textWidth` (`src/common/ui/terminal/textWidth.cpp`), used directly by list,
ordinary progress and USB rendering. Widths remain code-point approximations,
not grapheme or terminal-cell measurements. `terminalSize` retains terminal size
queries and prompt-header extraction. USB filename truncation lives in
`isocmd.common.write2usb.ui.truncate`. Keep list/preview, report and
prompt repaints inside a single nesting-aware `SyncOutput` scope. Construct
buffered progress and USB frames before opening the scope; overwrite progress
rows before clearing their tails. Do not retain a synchronized frame while
waiting for input.

Transfer and conversion workers buffer their verbose messages in
`BatchReporter` from `isocmd.common.ops.opResults`. Each worker publishes all pending
categories under one lock when a category reaches 50 entries or its batch
ends. Mount, conversion and file operations use `buildDisplaySrc()` from
`isocmd.common.ui.display.sourcePath` to honor the filename-only setting in result labels.

When changing presentation, keep rendering separate from actual operation
outcomes. Completed, skipped, failed and cancelled records must match the final
counters, including interrupted batches. A skipped item is not a successful
operation. Review both CLI and interactive reporting when changing shared results.

## 10. Building and testing

The [Makefile](Makefile) requires GCC 15+ and libstdc++'s C++23 standard library
module. It manages module compilation dependencies, a persistent `std` module
cache (`.std-cache/`), variant-specific build directories and unity compilation. The build derives module
names for the mapper and dependency graph from interface paths under `modules/`.
Each directory and the filename stem contribute one name component. Dependency
generation fails if the exported name does not match the path. Implementation
units still declare their owning module explicitly.
Normal builds are optimized with LTO. The dynamic executable is `isocmd`; a
static build produces `isocmd_static` and requires the appropriate static libraries.

Unity groups contain implementations of the same named module in the same
directory. The generator emits one module declaration and collects imports
before definitions, preserving original file names and lines for diagnostics.
Files with global module fragments compile individually. Hybrid builds
(`UNITY=1`) limit group sizes. Full builds (`UNITY=2`) combine all eligible
members of each group. Standalone sources retain their ordinary paths;
`V=1` additionally shows the full compiler commands.

```sh
make                     # optimized dynamic build
make FAST=1              # quick development build without LTO
make UNITY=0             # separate compilation of source files
make STATIC=1            # static build (with required libraries installed)
make V=1                 # show compiler commands
```

Keep generated build outputs and module caches out of source changes. The
primary linked system libraries are libmount and libblkid (util-linux); the
Windows writer additionally needs its partitioning and formatting tools.

Run the following as a regular user:

```sh
make test-unit           # unit and CLI behavioral tests
make test-converters     # byte-exact converter and CLI dispatch tests
make test-integration    # filesystem, cancellation, USB, import and PTY tests
make test-privileged     # optional mount/loop-device/USB tests; runner uses sudo
```

`SANITIZE=1` enables AddressSanitizer; `SANITIZE=2` enables ThreadSanitizer;
`SANITIZE=3` enables UndefinedBehaviorSanitizer (fails on the first detected violation).
Do not run separate make invocations concurrently for the same build variant.
The suites reuse production objects and use isolated fixtures, including generated
image files, PTY sessions and test-only syscall fault injection. Privileged tests
use disposable loop devices; never substitute a physical drive or live user data.
Synthetic image tests are valuable regressions, but do not establish exhaustive
real-image compatibility or physical USB bootability.

See [tests/README.md](tests/README.md) for the full test organization, safety
rules, coverage and known limitations.

## 11. Where to start making changes

| Change | Start reading here | Relevant tests |
| --- | --- | --- |
| CLI syntax or exit status | `src/cli/automation.cpp` and action handler | `make test-unit`; action-specific suites |
| Selection, filtering or sorting | `src/tui/selection/`, `src/common/filter/`, `src/common/util/naturalSort.cpp`, `src/tui/display/resort.cpp` | Unit and integration |
| File operations or database updates | `src/tui/proc/cpMvRmBatch.cpp`, `src/common/ops/`, `src/common/database/` | Unit and integration; privileged for mounts and ownership |
| Image compatibility | `src/common/ops/conversion/convert.cpp`, `src/common/converters/`, size estimation helpers | Converter suite; real-image comparisons |
| USB validation or writing | `src/common/write2usb/device/`, `hybrid/`, `windows/` and shared checksum/aligned I/O within the USB subsystem | Unit, integration and privileged |
| Cancellation or progress | Operation batch controller, `infra/cancellation.cppm`, UI reporting | Unit and integration; relevant privileged tests |
| Native input or terminal behavior | `src/common/input/lineEditor/`, `src/common/input/signalsAndTermios.cpp`, `src/common/ui/` | Native editor PTY and integration |
| Configuration or build behavior | `src/common/config/`, `Makefile` | Unit and affected build variants |

Prefer small changes within the responsible subsystem. Trace the interactive
and CLI callers of a shared backend, preserve cancellation and cleanup behavior,
and add a regression test for the changed contract. For conversion and USB
changes, validate the actual output bytes as well as the reported status.
