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
    Main[main.cpp] --> Menu[Interactive menus]
    Main --> CLI[frontend/cli/ CLI handlers]
    Menu --> Select[frontend/tui/selection/ selection sessions]
    Menu --> SearchUI[frontend/tui/search/ prompts]
    SearchUI --> Search[backend/search/ discovery]
    Search --> Cache[ImageCacheStore]
    Select --> TuiOps[frontend/tui/ops/ batch processing]
    Select --> USB[USB mapping and execution]
    Select --> Filter[backend/filter/ list filtering]
    SearchUI --> DB[backend/database/ persistence]
    Background[Background ISO import] --> Search
    Background --> DB
    TuiOps --> Batch[Shared batch execution]
    CLI --> Batch
    Batch --> Ops[backend/ops/ operation backends]
    TuiOps --> Counts[Structured batch counters]
    CLI --> Counts
    Counts --> Results
    CLI --> USB
    Ops --> Conv[backend/converters/ image extraction]
    TuiOps --> DB
    CLI --> DB
    USB --> Writer[Raw / Windows writer]
    Batch --> Pool[backend/threadpool/ workers]
    USB --> Pool
    TuiOps --> Results[frontend/util/ progress and results]
    CLI --> Results
    USB --> Results
```

This is a conceptual runtime map, not the complete C++ module import graph.
Shared state, terminal input, platform interfaces and utilities are used across
these paths; the code is organized by responsibility rather than strictly isolated
layers.

## 2. Source tree and modules

The public interfaces of project components are primarily in `modules/isocmd/`,
with implementations in `src/`. Module names follow their interface paths. The
source tree has the entry point `main.cpp` and two top-level directories,
`backend/` and `frontend/`; the interface tree mirrors them where interfaces
exist. For example, `isocmd.backend.ops.mounts.mount` is declared in
[`modules/isocmd/backend/ops/mounts/mount.cppm`](modules/isocmd/backend/ops/mounts/mount.cppm) and implemented in
[`src/backend/ops/mounts/mount.cpp`](src/backend/ops/mounts/mount.cpp).

Layering rules:

- Backend modules use `isocmd.backend.`; frontend modules use
  `isocmd.frontend.cli.`, `isocmd.frontend.tui.` or `isocmd.frontend.util.`.
- Backend modules import no frontend modules.
- Shared presentation imports neither CLI nor TUI, and CLI and TUI do not import
  each other. Application startup may import both.
- Backend engines publish structured diagnostics and `frontend/util/display`
  renders them (see [Results and diagnostics](#results-and-diagnostics)).

| Path | Responsibility |
| --- | --- |
| [`modules/isocmd/`](modules/isocmd/) | Named C++ module interfaces, exported types, shared declarations and selected inline implementations. |
| [`src/main.cpp`](src/main.cpp) | Program startup, frontend dispatch, interactive lifecycle and shutdown. |
| [`src/frontend/cli/`](src/frontend/cli/) | CLI argument parsing, action dispatch, batch handlers and exit status. |
| [`src/frontend/tui/`](src/frontend/tui/) | Interactive menu, selection, prompts, settings editor and USB mapping. |
| [`src/backend/`](src/backend/) | Shared execution subsystems and infrastructure. |
| [`src/frontend/util/`](src/frontend/util/) | Presentation and terminal components used by both frontends. |
| [`src/frontend/util/display/`](src/frontend/util/display/) | Shared themes, appearance application and diagnostic rendering; source-path labels are defined in the corresponding module interface. |
| [`src/frontend/cli/ops/`](src/frontend/cli/ops/) | Command-specific automation handlers, with shared CLI logic in `shared/workflow.cpp`. |
| [`src/frontend/tui/selection/`](src/frontend/tui/selection/) | Interactive ISO and image selection sessions, staged selections and list state. |
| [`src/frontend/tui/list/`](src/frontend/tui/list/) | List loading, rendering and sorting. |
| [`src/frontend/tui/nav/`](src/frontend/tui/nav/) | Menus and page navigation. |
| [`src/frontend/tui/platform/`](src/frontend/tui/platform/) | Interactive elevation requests, prompts and child settings. |
| [`src/frontend/tui/ops/`](src/frontend/tui/ops/) | File operation prompts, interactive batch scheduling, progress accounting and follow-up. |
| [`src/backend/ops/`](src/backend/ops/) | Shared operation results, mounting and unmounting (`mounts/`), file operations (`cpMvRm/`) and conversion dispatch (`convert.cpp`). |
| [`src/backend/converters/`](src/backend/converters/) | Format-specific native disk-image conversion implementations; shared decoder and sector extraction implementations reside in named modules. |
| [`src/backend/search/`](src/backend/search/) | Backend directory traversal, image discovery and image cache ownership (`images/cache.cpp`); interactive prompt controllers live in `frontend/tui/search/`. |
| [`src/backend/database/`](src/backend/database/) | Persistent ISO list, cleanup, imports and background refresh; the database module interfaces also own the in-memory ISO list. |
| [`src/backend/filter/`](src/backend/filter/) | Query parsing, matching and filtered list synchronization; preview lives in `frontend/tui/filter/`. |
| [`src/frontend/util/editor/`](src/frontend/util/editor/) | Native line editor and its README. |
| [`src/frontend/util/editor/bindings/`](src/frontend/util/editor/bindings/) | Completion, hotkeys and confirmation mode. |
| [`src/frontend/util/output/`](src/frontend/util/output/) | Verbose results and reports in `verbose.cpp`, with progress rendering and resize monitoring in [`bar/`](src/frontend/util/output/bar/). |
| [`src/frontend/util/terminal/`](src/frontend/util/terminal/) | Signal handling, terminal modes, dimensions, text width and synchronized output. |
| [`src/frontend/util/prompts/`](src/frontend/util/prompts/) | Pause prompts and resize callbacks. Pagination lives in `frontend/tui/nav/`. |
| [`src/backend/write2usb/`](src/backend/write2usb/) | Device discovery, USB execution, telemetry, raw and Windows writers; mapping lives in `frontend/tui/write2usb/`. |
| [`src/backend/threadpool/`](src/backend/threadpool/) | Reusable worker pool, task queue and completion machinery. |
| [`src/backend/config/`](src/backend/config/) | Configuration defaults, loading, validation and paths for settings, history and the database. Interactive settings live in `frontend/tui/config/`. Persistence failures return structured diagnostics; palette application and diagnostic rendering live in `frontend/util/display/`. |
| [`src/backend/text/`](src/backend/text/) | Natural sorting, string handling and thread-local string caches. |
| [`src/backend/units/`](src/backend/units/) | Shared decimal speed and binary size formatting. |
| [`modules/isocmd/backend/app/`](modules/isocmd/backend/app/) | Application-wide execution mode and single-instance lock state. |
| [`modules/isocmd/backend/infra/`](modules/isocmd/backend/infra/) | Cancellation, refresh coordination and scope guards. |
| [`src/backend/platform/`](src/backend/platform/) | Ownership resolution and privileged process handoff. |
| [`modules/isocmd/backend/platform/posix.cppm`](modules/isocmd/backend/platform/posix.cppm) | Linux/POSIX types, constants and direct libc declarations. |
| [`modules/isocmd/backend/platform/fileOwnership.cppm`](modules/isocmd/backend/platform/fileOwnership.cppm) | Invoking user and group ownership resolution. |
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

The TUI coordinates batches through `tui.ops.convert`, `tui.ops.cpMvRm.workflow`
and `tui.ops.mount`. The backend declares file-operation worker inputs and
execution in `isocmd.backend.ops.cpMvRm.engine`. The shared progress renderer has its
own `isocmd.frontend.util.output.bar.progress` interface. The mount and conversion CLI handlers
share operand validation through `collectInputs()` in
[`src/frontend/cli/ops/shared/workflow.cpp`](src/frontend/cli/ops/shared/workflow.cpp).
Only mount uses `scanDirectory()`.

## 3. Application lifecycle and execution paths

Start with [`src/main.cpp`](src/main.cpp). After initializing the locale,
`main()` checks for a private elevated batch. That path uses settings supplied
by the parent and skips configuration file loading. For all other invocations,
`main()` loads the user configuration and applies appearance settings before
dispatching a CLI command or entering the interactive menu.

### Interactive mode

With no arguments, `main()` prepares caches, keybindings and signal handling,
acquires the interactive advisory lock (`/tmp/isocmd.lock`), optionally starts a
background database import and enters the main menu.

[`src/frontend/tui/nav/menu.cpp`](src/frontend/tui/nav/menu.cpp) routes the user to ISO management, legacy
image conversion, database refresh or settings. The shared selection loop in
`select.cpp` maintains the active list, filtering,
pagination and pending selections. It dispatches selected entries to the relevant
batch processor or the USB writer interface. The `isocmd.frontend.tui.selection.select` module
exports only the two selection entry points. List loading is owned by
`isocmd.frontend.tui.list.loader` (`src/frontend/tui/list/loader.cpp`); pagination,
operation input processing, USB dispatch and result reporting are imported
from their respective interfaces (`tui.nav.pagination`,
`tui.ops.convert`, `tui.ops.cpMvRm.workflow`, `tui.ops.mount`,
`util.write2usb.dispatch` and `util.output.verbose`).

### On-demand privileges in the interactive menu

Start the installed program or a trusted local build as the ordinary user. Mount, unmount and Write2USB
resolve selection indices against the current list before requesting privileges.
An empty selection returns locally. A root session uses the original direct path.
All other operations stay in the original process.

The [TUI elevation module](src/frontend/tui/platform/elevation.cpp) owns selection and
settings encoding, request validation, password prompt formatting and result
messages. The [platform module](src/backend/platform/elevation.cpp) resolves
the executable, passes opaque bytes through a sealed memory file, starts and
waits for sudo, and handles terminal access. It imports no frontend code.

The platform module uses `/usr/bin/isocmd`
when that root-owned, non-group/world-writable regular file matches the running
image. For other builds the TUI includes the build path in the password
prompt, and the platform module passes
`/proc/<parent-pid>/exe` to sudo. The parent stays alive until the child exits.
This avoids PATH lookup and keeps a concurrent rebuild from changing the
requested image. Only elevate builds you trust. Sudo policy and procfs access
still apply. There is no retry with the installed package on refusal.

The parent spawns `/usr/bin/sudo -H` once per batch with the selected
executable, private protocol version and action. Sudo handles authorization on
the controlling terminal. The operation notice is part of sudo's `-p` prompt,
so a cached or passwordless run starts silently. On the dedicated operation screen sudo's
prompt clears stale rows and scrollback on each attempt and redraws from
home. It spares the preceding row for a one-line retry message when the
new layout fits. A shorter window can leave room only for the prompt. If selection diagnostics precede the
prompt, the parent saves the cursor below them instead. Sudo owns input
during authentication. The terminal handles live reflow, and the parent
does not repaint over sudo or PAM messages on resize. Prompt spacing is
chosen at launch. On failure, the return prompt leaves the existing transcript
in place and lets the terminal reflow it without clearing scrollback. No authentication
probe is needed. Only the child receives the sealed Linux memory file
as standard input. The NUL-delimited paths and fixed list of display, worker and
USB preferences fit in a bounded 16 MiB request, independent of the argv limit.
A seal prevents changes during authentication. It does not authenticate the
caller or pin the underlying source files. Keep normal sudo authentication and
do not grant passwordless access to the private entry point.

The child requires effective UID zero, a sealed request, a terminal, validated
settings and an allowed action. It accepts absolute ISO paths or, for unmount,
canonical directories immediately under `/mnt/ISOs`. It reconnects terminal
input before starting the existing TUI workflow. Device names never cross the
boundary. USB discovery, mapping, confirmation, identity revalidation and
writing all happen in this same child. The child waits for draining USB work
before exiting, so cancellation can delay the return to the parent menu.

The child skips the interactive lock, startup import and configuration file
loading. The parent retains its session, database and history. Child status 20
keeps the filtered unmount view when no unmount completed. Status zero means
the interactive workflow returned normally, including any per-item errors
shown by its progress and results screens. The parent reports cancellation when
SIGINT terminates the process it waits for, or when that process exits with
code 1 or 130 and the parent observed a cancellation request. Mount, unmount
and Write2USB clear the cancellation flag before processing a selection.
Without a parent interrupt, codes 1 and 130 indicate failure. Other signals
and launch errors also indicate failure. The parent never retries a batch.
A sudo policy that replaces standard input with a logging pipe cannot carry
the sealed file and the request is rejected.

### Non-interactive mode

`handleCliOps()` in
[`src/frontend/cli/automation.cpp`](src/frontend/cli/automation.cpp) parses arguments into
a module-private `ParsedArgs` with a single `CliAction` value and dispatches to `handleMount()`, `handleUmount()`,
`handleImport()`, `handleConvert()` or `handleWriteUsb()`. Each handler lives in the
corresponding action file in `src/frontend/cli/ops/`. CLI execution returns before interactive
menu initialization and does not acquire the interactive single-instance lock.

`import` resolves explicit operands to absolute paths and uses the same
`discoverIsoPaths()` traversal as interactive ImportISO. The CLI passes its
depth limit for each explicit root. The interactive caller retains unlimited depth.
Worker callbacks collect unique traversal errors under a mutex. The CLI prints
them to stderr after the search unless silent or cancelled. It combines discovered
paths with explicit files and merges distinct rows through `saveToDatabase()`
once per scan. It leaves terminal input, folder history and
stale entries alone, subject to normal database capacity limits. Path errors
allow a partial import and produce exit status 1. After database handling,
non-silent imports print the Found/New summary even if all operands or scans
failed. Missing operands, cancellation before a completed save and database
save failures return before the summary. Only this caller supplies
a cancellation flag to interrupt the writer lock wait and check for cancellation
before atomic replacement.

The CLI controls validation, silent mode and exit codes. The shared command
implementation in `src/frontend/cli/ops/shared/workflow.cpp` collects mount and conversion
inputs and prints grouped summaries through `printSummary()`. Interactive
results use `verbosePrint()`. Both call `formatVerboseLine()` for individual
entries. After each handler validates its paths,
`executeMountBatch()` owns progress, scheduling and exit status for both mount
and unmount. Both CLI and interactive execution attempt to remove `/mnt/ISOs`
if it is empty after either operation.

`BatchProgress` owns the ordinary operation counters and joins the renderer
before their destruction. Both interfaces dispatch conversions through
`runConvertWorkers()` and use the format metadata in `shared/imageFormat.cppm`.
Copy, move and delete are interactive operations, not CLI actions.

The `c2iso` format flags are combinable and extension-specific, including
extensions that share a backend. They may appear in any order with `--silent`
and `-dN` before the first path. Without format flags, all supported extensions
remain eligible; CLI and interactive conversion accept the same extensions.

### Operation entry points

| Operation | Interactive entry point | Shared backend |
| --- | --- | --- |
| Mount / unmount | `processInputForMountOrUmount()` (`frontend/tui/ops/mount.cpp`) | `mountIsoFiles()` / `unmountISO()` |
| Copy / move / delete | `processInputForCpMvRm()` (`frontend/tui/ops/cpMvRm/workflow.cpp`) | `executeFileOperationChunk()` and `ops/cpMvRm/{cp,mv,rm}.cpp` |
| Convert to ISO | `processInputForConversions()` (`frontend/tui/ops/convert.cpp`) | `convertToISO()` |
| Write to USB | `writeToUsb()` (`frontend/tui/write2usb/workflow.cpp`) | `writeIsoToDevice()` |

The `src/frontend/tui/ops/` controllers generally resolve selection tokens, group or distribute
jobs, schedule workers, track completion and publish results. CLI handlers perform
analogous orchestration from filesystem paths rather than interactive list indices.

Mount, unmount and conversion controllers in both modes, as well as interactive
file operations, use [`isocmd.backend.threadpool.workerGroup`](modules/isocmd/backend/threadpool/workerGroup.cppm)
for synchronous worker submission and waiting. Worker partitioning, cancellation,
validation and reporting policies remain with the callers. USB execution retains
its separate lifetime and drain contracts.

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
formatting and closes the lock descriptor. The file stays in place so successive
sessions always lock the same inode. See `cleanupAndExit()` in `main.cpp`.

### Results and diagnostics

**Counters and storage.**
[`isocmd.backend.ops.shared.results`](modules/isocmd/backend/ops/shared/results.cppm) provides:

- `OperationBatchResults`: atomic byte and outcome counters.
- `OperationResultCounts`: a plain snapshot of successful, failed, skipped and
  cancelled counts. Cancellation can be a subset of failures, as in conversion,
  so the four need not sum to the batch size. Take the final snapshot after
  workers finish.
- `VerboseResultStore`, `VerboseSets`, `BatchReporter`, synchronized result
  publication and monotonic timing. The store owns its mutex, also accepts owned
  structured transfer records under that lock and clears them between batches.

**Publication.** Transfer and conversion workers buffer structured outcomes and
publish them through the shared result store. Backend engines publish owned, presentation-independent records
(`isocmd.backend.ops.shared.diagnostics`) and do not import frontend display,
theme or source-path modules.

- Copy, move and removal workers publish only structured records, every 50
  records, and flush the remainder at chunk completion.
- Conversion workers flush when a category reaches 50 entries or their batch ends.
- Mount and unmount publish compact records; mount-point naming stays in the
  backend paths module. A mount context initialization failure is one
  batch-level record, rendered once before per-image failures.
- USB validation and configuration persistence also publish structured records.
- Silent CLI mount, unmount and conversion batches create no records.
- A single-destination move retaining its source emits a failed diagnostic but
  keeps completed-task accounting; deferred multi-destination cleanup failures
  keep failed-task accounting.

**Rendering.** `isocmd.frontend.util.output.verbose` presents the published
results. The diagnostic renderer (`isocmd.frontend.util.display.diagnostics`,
implemented in `src/frontend/util/display/diagnostics/`) separates result
ordering and mount rendering (including sorted mount/unmount output), file
operations, USB validation and configuration messages.

- Producers keep original path components. The frontend shortens paths and
  applies themes; `buildDisplaySrc()` honors filename-only settings in result
  labels. Successful conversion output paths are unchanged.
- The interactive frontend renders and deduplicates transfer records alongside
  legacy results. Conversion and transfer summaries share one renderer for CLI
  and TUI: within each outcome group it sorts borrowed record references by
  natural filename order, breaks ties by rendered text and suppresses duplicate
  lines. Ties of up to 256 records are formatted once. Larger groups are sorted
  in runs of 256 and merged with one formatted line per run. The merge formats
  each remaining record a second time. Only temporary references are reordered,
  so the original records remain available for repaint.
- The frontend holds a `ScopedVerboseResults` guard through worker completion and
  any summary or resize repaint. Leaving the operation releases all four record
  buffers, including when verbose output is declined.

## 4. Discovery, database and list state

### Database and history

The persistent database is a newline-separated list of ISO paths, not a relational
database. Paths are derived from `HOME` and declared in
[`modules/isocmd/backend/config/paths.cppm`](modules/isocmd/backend/config/paths.cppm).

- Database: `~/.local/share/isocmd/database/iso_commander_database.txt`
- Configuration: `~/.config/isocmd/config`
- Folder history and filter history reside in the database directory.
  ImportISO and Convert2ISO searches persist entries in a single shared
  folder history. Copy/move destination prompts load that history for
  recall without saving paths or edits. Explicit history clearing remains
  available. Existing entries are retained across upgrades.

[`src/backend/database/storage.cpp`](src/backend/database/storage.cpp)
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

Database settings include `auto_import` (formerly `auto_update`) and
`capacity` (1–10 MiB, default 1). CLI and interactive writers
read the atomic byte limit once per rewrite and retain the newest complete
rows that fit, including newline separators. Changing the capacity alone leaves
the database untouched. An incomplete or failed configuration read publishes
zero internally. Writers then reject rewrites above 1 MiB before removing
any rows, and settings cannot overwrite the unreadable configuration.
A missing or invalid capacity is recovered from the existing database size, rounded
up to whole MiB and clamped to 1–10; a new database defaults to 1 MiB.
Previously supported capacities of 11–64 MiB migrate to 10 MiB regardless of
the current database size. Configuration migration does not rewrite the database;
the next database mutation that rewrites the file retains the newest rows that
fit, without deleting the underlying ISO files.
Explicit resets still use 1 MiB. Pagination belongs to Display. History shows
`folder_path_history_lines` as `folder` and `filter_history_lines` as `filter`.
A zero limit disables prompt recall and saving for that history while preserving
its file. Automatic imports and manual refreshes can still scan saved folders.

Imports and cleanup read complete snapshots, retrying short and interrupted reads.
An identical ordered batch skips the merge table after the locked snapshot
is parsed. Other imports merge views into the snapshot and incoming batch while both remain
alive. Lists returned to callers own their paths. Normal ISO-list cleanup uses `lstat` to prune confirmed missing paths and
final symbolic links, including links imported by older versions. It removes
database rows only. Cleanup runs on entry to a non-unmount ISO selection session,
after ISO operations in that session, and on pending ISO-list refresh events,
not on ordinary selection-loop iterations. Selection Help keeps the ISO session active.
A refresh queued during Help runs before the first list redraw on return.
Pruning marks the list dirty and leaves
the displayed snapshot intact until reload. This lets a committed filter detect
new matches even when the same refresh removes stale rows. If the refreshed
list is empty, dismissing the notice ends selection and discards any unfinished
command. Inaccessible paths remain in the database. A failed merge is reported separately
from an unchanged database. The merge counts unique new rows retained after
eviction so the UI needs no second hash table. Settings are serialized into a
sibling temporary file, synced and closed before replacement.

The search controller calls `finalizeDatabaseRefresh()` in
`isocmd.backend.database.refresh` before rendering the report. Finalization
delegates persistence to `saveToDatabase()` in `isocmd.backend.database.storage`.

Imports skip paths containing CR, LF or NUL because database rows are line-delimited.
Root state files require root-owned directories without untrusted write access
except sticky ancestors. Root rejects symlinks in those paths.
The frontend escapes ASCII control bytes in path and device labels before adding colors.

New conversion outputs and
existing regular ISO destinations are passed back to the batch controller for
database import. Interactive and CLI conversion and interactive copy/move pass
collected paths directly to `saveToDatabase()` in one batch, without serializing
paths through a delimiter. Copy/move also registers existing regular destination
files reported as `ISOalrExists (use -o)`, including batches with no successful
transfers. Conflict reporting, counters and overwrite protection are unchanged;
registration does not imply a successful transfer or matching file contents.

### Search and background import

[`src/frontend/tui/search/prompts.cpp`](src/frontend/tui/search/prompts.cpp) owns the shared folder prompt,
history, progress callbacks and scan errors for ISO imports and conversion searches.
Both searches normalize roots at the prompt with `normalizeIsoSearchPath()`,
then group and traverse them in `backend/search/traversal.cpp`.
Directory scans skip all nested links, including broken links and loops.
Explicit directory roots and parent directory components may be links.
For `import`, `mount` and `c2iso`, `pathOperandStatus()` checks the final
entry before canonicalization. Only directory links qualify as explicit
roots. File links are rejected even when the target is a regular image.
USB writing applies this policy to the source image only. USB device
aliases still go through canonical device validation.

`src/frontend/tui/search/commands.cpp` owns ISO and disc-image search command dispatch, shared help and history
commands, statistics rendering, and image cache clearing/listing; ISO database
clearing is delegated to the persistence backend.

[`isocmd.backend.database.bgImport`](modules/isocmd/backend/database/bgImport.cppm)
exports `backgroundDatabaseImport()`. Startup and interactive selection launch it
on a worker to scan saved folders, including those from conversion searches.
The [implementation](src/backend/database/bgImport.cpp) imports
`isocmd.backend.database.storage` for path normalization and persistence.
Distinct saved paths sharing their first three components trigger one recursive
scan of that common prefix. A lone deep path stays narrow. Saved roots with
at most two components and a saved descendant scan only their direct files.
Each group skips explicitly saved subtrees during parent traversal and scans
them separately, preserving explicit directory links and their spelling.
Bounded workers claim groups dynamically. The coordinator joins the workers
and signals completion immediately after persistence, including on failure.
The main menu and ISO list keep their own 500 ms visual feedback interval.
Both searches retain matches visited before the first filesystem error in each
root and report the root with the native filesystem diagnostic. Parent scans skip explicitly requested subdirectories. Each such root is
scanned separately unless cancelled, so a later error cannot repeat earlier visits.
The ISO list arms its completion watcher before reading the display snapshot.
During the watcher interval, ordinary redraws keep the current ISO snapshot.
The first draw of each selection session and redraws after explicit operations
consume pending database changes immediately, including entry-time cleanup.

Interactive searches, CLI import and background import share search-root normalization
before deduplication and directory grouping. Redundant separators and dot
components are removed; parent components are resolved without changing the
filesystem target. Explicit symlink roots retain their spelling. Saved history
retains the original entered spelling. Existing database entries are not rewritten.

ISO traversal (`isoTraversal.cpp`) and legacy-image scanning
(`images/discovery.cpp`) live in `src/backend/search/`; interactive search
controllers and the search editor guard live in `src/frontend/tui/search/`. The backend
interfaces are `isocmd.backend.search.isoTraversal` and
`isocmd.backend.search.images.discovery`. Both report raw progress, filesystem
errors and observed cancellation through optional `SearchCallbacks` defined in
`isocmd.backend.search.reporting`.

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

### Image discovery and cache

Legacy-image discovery and cache selection use the canonical `ImageFormat`
enumeration and shared format-key lookup. Its lexical path normalization
preserves legacy path spelling. Within each group, parent scans skip explicitly
requested descendants. The traversal scans those roots separately in lexical
order, even if an ancestor scan fails. Cancellation stops further scans.
Conversion dispatch uses the shared
`ImageFormat` type and the same supported extensions in CLI and interactive discovery.

The conversion CLI and interactive Convert2ISO share grouped image traversal in
`backend/search/images/discovery.cpp`. CLI conversion uses `discoverImageFiles()`
to scan eligible extensions in one pass, skips nested symlinks and leaves the
interactive image caches untouched. Traversal and CLI planning use the same
three-byte suffix classifier on native paths. CLI input collection filters
canonical file operands before combining them with directory matches. Exact
suffix filters distinguish backend aliases. A single uncached search group runs on the calling
thread, while multiple groups use the shared thread pool. Interactive cache
searches retain worker-based traversal.

[`isocmd.backend.search.images.cache`](modules/isocmd/backend/search/images/cache.cppm) owns
`ImageCacheStore`, with eight typed cache entries, each containing a file vector
and its mutex. The menu passes its `ImageFormatInfo` through search and selection,
so cache access and conversion use the same typed format. Consumers import
`isocmd.backend.search.images.cache` directly and access the corresponding entry through
`imageCaches.entry(kind)` on the UI thread after workers join, or while holding the
entry mutex.

Interactive image discovery takes one immutable `lookupSnapshot()` before
submitting directory tasks and shares it by const reference until all submitted
tasks finish, including on submission failure. The snapshot owns both path bytes
and lookup nodes in a monotonic memory resource released after the scan.
The live merge uses a separate temporary resource for its borrowed keys.
The cache mutex is not held during
traversal. Conversion cleanup uses `erasePath()`; both operations lock the owning
entry when accessing the live cache. After workers join, an empty destination
takes ownership of the first result table. Populated destinations merge unique
nodes without copying paths. The live cache is merged only if cancellation has not been requested
at the commit boundary; cancelled discoveries are discarded while existing cache
entries and processed-file counts are preserved. Empty discovery results skip
rebuilding the live-cache lookup set; nonempty results still deduplicate under
the entry mutex. ISO and legacy-image traversal match filename extensions using
non-owning views of native Linux paths.

### List and session state

`isoListStore` (an `IsoListStore` in `isocmd.backend.database.isoList`, which also
owns its mutex) is the in-memory ISO list. `RefreshState` carries
`RefreshCoordination`, `IsoListViewState` and `WorkerCoordination` by value.
The three groups separate access responsibilities without changing session lifetime:

| State group | Responsibility |
| --- | --- |
| `RefreshCoordination` | Atomic redraw requests, suppression, screen flags and filtering indicator. |
| `IsoListViewState` | Editor-thread-owned filtering, selection and pagination. |
| `WorkerCoordination` | Import and watcher lifecycle, cancellation, completion notification and output synchronization. |

[`isocmd.backend.selection.state`](modules/isocmd/backend/selection/state.cppm)
defines the editor-owned `PendingIsoSelection`, `SelectionViewState` and
`IsoListViewState` types. ISO and conversion views share the `SelectionViewState`
definition but own independent instances of it. List reload helpers borrow `IsoListViewState`,
pending-selection synchronization borrows `SelectionViewState`, and import
traversal helpers borrow `WorkerCoordination`. Background tasks retain the
parent session when their lifetime requires shared ownership. The output mutex
serializes list output only. Import completion is published under `importMutex`
and does not wait for rendering. ISO selection blocks filtering during both the import and the watcher's
500 ms banner interval, and displays the filtering-lock notice during that interval.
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
| `IsoListStore::dirty_` | `isocmd.backend.database.isoList` |
| `isNonInteractive` | `isocmd.backend.app.mode` |
| `ITEMS_PER_PAGE` | `isocmd.backend.config.display` |
| `lockFileDescriptor` | `isocmd.backend.app.instanceLock` |

These variables retain their process-wide storage duration, initial values and
existing synchronization contracts.

### Selection, sorting and filtering

The selection and filter code preserves the relationship between the displayed list
and the underlying paths as lists are refreshed or reordered. Staged selections
must not silently change targets when displayed indices change.
When a database reload changes the sorted ISO paths, the editor silently clears
unfinished numeric input, including text retained by navigation hotkeys.
A redraw with identical paths preserves the input.

The `isocmd.frontend.tui.selection.pending` module owns path staging, index resolution,
range compression and ISO pending-display projection (`pending.cpp`).
The `isocmd.frontend.tui.selection.guards` module (`guards.cppm` and
`guards.cpp`) contains selection-specific scope guards. Both ordinary
tokenization and pending selection use
`isocmd.frontend.tui.input.parsing.indices` for strict positive indices and inclusive ranges;
ordinary tokenization retains its diagnostic categories, while pending selection
handles the caret suffix and silently ignores invalid tokens. To display staged
indices, search directly for one path or scan source order against the staged
set until all matches are found. For sparse selections on large lists, a 2 KiB
bitset skips definite misses. Every possible match still requires exact path
equality. Pressing P uses the same lookup. When paths
are missing, pruning borrows the matched source paths and removes only stale
entries, preserving selection order and duplicates. Generic atomic
flag restoration lives in `isocmd.backend.infra.scopeGuards`, and both selection and
filter prompts use `isocmd.frontend.util.prompts.pause` to rewind onto the fixed prompt row.
The filter prompt does not depend on selection-specific helpers.

Natural sorting lives in `src/backend/text/sort.cpp`. Mount-point component
parsing lives in `src/backend/ops/mounts/paths.cpp`. Full-path sorting uses a
dedicated comparator that skips the shared directory prefix. Filename-only
comparisons locate the final slash with `memrchr` where GNU extensions are
enabled and `string_view::rfind` otherwise. Both modes use the same
`sortFileChunks()` template for chunk sorting and merging.
Strictly ordered chunks skip sorting, and adjacent runs merge only if their boundaries overlap.
Image selection sorts a nonempty backing cache once and copies it into the
unfiltered working list. Filtered lists still sort independently. When conversion
removes cached paths, selection refreshes the working list and any filtered
indices after workers join. Losing the last match restores the full list.
An empty cache ends selection. Filtering has separate
interfaces for backend and interactive responsibilities:

| Module (`isocmd.…`) | Responsibility |
| --- | --- |
| `backend.filter.query` | Query grammar, matching, subset matching and borrowed path projections; no display state. |
| `backend.filter.engine` | Committed filter, original source indices, list commit and synchronization across refreshes (`engine.cpp` and `sync.cpp`). |
| `frontend.tui.filter.prompt` | One shared filter prompt, history, display-mode selection and preview orchestration. |
| `frontend.tui.filter.livePreview` | Live preview, incremental matching, editor hooks and preview lifetime. |

The prompt passes the chosen path projection explicitly to both the commit
backend and preview. The matcher and committed-state backend do not import
interactive modules. The preview owns a contiguous lowercase buffer and binds
per-entry views after the buffer is complete. These views remain valid through
each query and its worker joins. Page and resize redraws reuse the matches for
an unchanged query. Enter borrows the prepared keys for the same source and
projection, then independently evaluates the submitted query against the full
list before changing the view. Live preview does not modify the committed filter. A
non-trivial Enter submission replaces it. No-match and all-match submissions
retain the existing view. A preview window borrows the source strings and any
matching indices through `StringListView`. Both must remain stable until rendering
finishes. On filtered database refresh, the old vector backs temporary path views until
matching finishes. The backend retains displayed paths, tests only
new candidates and collects matches in source order. Filename-only toggles reorder
committed matches in the sorted source order and rebuild their indices without
reapplying the query. Keep filtering independent
of destructive operation logic.

## 5. Mounting and filesystem operations

[`src/backend/ops/mounts/mount.cpp`](src/backend/ops/mounts/mount.cpp) detects supported image layouts, determines
filesystem/mount parameters, checks existing mounts and performs the actual mount
using libmount. Mount targets are created under `/mnt/ISOs/`, with a deterministic
path-derived suffix to distinguish identical filenames. `ops/mounts/umount.cpp` handles
unmounting and mount-directory cleanup. After a failed lazy detach, an empty
directory counts as stale only if the kernel actually removes it. An empty
filesystem can still be mounted.

[`src/backend/ops/cpMvRm/engine.cpp`](src/backend/ops/cpMvRm/engine.cpp) contains common dispatch and verbose result reporting.
A `Transfer` tracks one source across destinations, including whether a
multi-destination move still needs to remove the source after copying.
Copy, move and delete reject stale selections whose final entry has
become a symbolic link. Copy and move require regular files before dispatch
to avoid opening a FIFO during buffered fallback. The worker checks the source with `lstat` and
the copy path rechecks the entry before publication.
Destination identity checks leave the final symbolic link unresolved.
The source entry itself, including through directory aliases, is rejected
as `SameFile` even with `-o`. An overwrite can replace a distinct
destination link without modifying its target. A copy can replace a
distinct hardlink with an independent file.
Moves onto hardlinks remain rejected to avoid a successful no-op rename.
Before worker dispatch, only the parent directories of selected source
paths are resolved. Transfers cannot overwrite another
selected source, even with `-o` or through a directory alias (`SelectedSource`).
Transfer destination prompting, validation and deletion confirmation live in `src/frontend/tui/ops/cpMvRm/prompt.cpp`
(`isocmd.frontend.tui.ops.cpMvRm.prompt`); reusable editor scope guards live in
`src/frontend/tui/input/editorGuards.cpp` (`isocmd.frontend.tui.input.editorGuards`). The actual copy, move
and removal implementations are separated into `cp.cpp`, `mv.cpp` and `rm.cpp`
within `src/backend/ops/cpMvRm/`. Their common module interface is
`isocmd.backend.ops.cpMvRm.engine`.
The transfer backend, file operation prompt and conversion dispatcher import
[`isocmd.backend.platform.fileOwnership`](modules/isocmd/backend/platform/fileOwnership.cppm) directly. Its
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
Without overwrite permission, copies and same-device moves use Linux
`renameat2(RENAME_NOREPLACE)` so a destination that appears after validation
survives. Filesystems without support fail safely. Before publication, rename
or move-source removal, the transfer compares the original device, inode,
size and modification time with the current source path. These checks detect
ordinary replacements and edits. They cannot exclude a change after the last
check or an edit that leaves all compared metadata unchanged.
Cancellation and errors must not be reported as successful copies. Use filesystem paths rather than string
concatenation when constructing destination paths.

Mount, unmount and USB writing require root privileges. Ordinary ISO discovery,
conversion and permitted file operations do not inherently require root.

## 6. Conversion pipeline

[`isocmd.backend.ops.convert`](modules/isocmd/backend/ops/convert.cppm) exports the common
conversion interface, including `convertToISO()`, `ConversionBatchData`,
and `runConvertWorkers()`. Each batch borrows one `OperationBatchResults` and a
mutex-protected output vector. The dispatcher and size estimator import
[`isocmd.backend.converters.api`](modules/isocmd/backend/converters/api.cppm) for six backend
entry points and five format-specific size estimators. The `ImageFormat` enumeration
is exported by [`isocmd.backend.converters.shared.imageFormat`](modules/isocmd/backend/converters/shared/imageFormat.cppm)
and imported by the conversion interface.
[`src/backend/ops/convert.cpp`](src/backend/ops/convert.cpp) implements batch dispatch, input
validation, output naming, existing-destination checks, outcome reporting and
cleanup of failed or cancelled conversions. Each job uses a private directory
beside its destination and addresses it through Linux /proc/self/fd. Publication
uses renameat2 with RENAME_NOREPLACE. A concurrent destination is preserved.
Copies and conversions set ownership through descriptors. Renames preserve ownership.
DAA decoded chunks and index buffers and UIF index buffers are limited to
64 MiB each. UIF compressed blocks have a 256 MiB limit per input or output buffer.
Both controllers build a list of `ConversionTask` values, each pairing a path
with its backend. The interactive controller uses the selected format. The CLI
groups inputs by backend. Both pass their worker count to `runConvertWorkers()`.
Workers claim indices from a shared atomic counter and continue claiming after
a stop request so the dispatcher can account for cancelled items. Once workers
finish, the controller imports new and existing regular ISO paths in one batch.

| **Input formats** | **Backend implementation** |
| ----------------- | -------------------------- |
| BIN / IMG (raw data, not textual descriptors) | [`ccd2iso.cpp`](src/backend/converters/ccd2iso.cpp) |
| MDF | [`mdf2iso.cpp`](src/backend/converters/mdf2iso.cpp) |
| NRG | [`nrg2iso.cpp`](src/backend/converters/nrg2iso.cpp) |
| DAA / GBI | [`daa2iso.cpp`](src/backend/converters/daa2iso.cpp) |
| UIF | [`uif2iso.cpp`](src/backend/converters/uif2iso.cpp) |
| B5I / BWI | [`b5i2iso.cpp`](src/backend/converters/b5i2iso.cpp) |
| CDI | [`cdi2iso.cpp`](src/backend/converters/cdi2iso.cpp) |
| PDI | [`pdi2iso.cpp`](src/backend/converters/pdi2iso.cpp) |

The CCD, NRG, UIF, B5I, CDI and PDI backends implement `isocmd.backend.converters.api` in separate files. DAA and MDF own their entry points and format-specific types.
The CCD backend also imports `isocmd.backend.converters.ccd2iso` for format-specific types.
BIN/IMG conversion requires at least one complete 2,352-byte Mode 1 or Mode 2
sector. A leading end marker or a short first sector fails before output creation.
After valid data, an end marker stops conversion and an incomplete trailing sector
is ignored.

CCD and MDF process up to 64 sectors per batch. Both advance progress by the
number of payload bytes written after each successful write. If a CCD batch
read fails with EIO, extraction retries one sector at a time for the rest of
the image. A complete end marker makes errors in later data irrelevant.

The dispatcher and size estimator import the following interfaces directly.

- [`isocmd.backend.converters.mdf2iso`](modules/isocmd/backend/converters/mdf2iso.cppm) exports `convertMdfToIso()`.
- [`isocmd.backend.converters.daa2iso`](modules/isocmd/backend/converters/daa2iso.cppm) exports `convertDaaToIso()` for both DAA and GBI.

Two named modules in `modules/isocmd/backend/converters/decoding/` contain reusable decoding implementations:

- [`legacySector.cppm`](modules/isocmd/backend/converters/decoding/legacySector.cppm)
  provides common sector layout and filesystem validation, output-size estimation
  and cancellation-aware extraction for B5I/BWI, CDI and PDI. Each conversion
  reads up to 64 sectors at a time into one reusable allocation (at most 281 KiB).
  Cooked sectors pass through directly. Raw sectors retain individual sync and
  Mode 1 checks before copying payloads into a separate region. The supported CDI v3.5
  two-session audio/data layout uses 2,336-byte Mode 2 Form 1 sectors with
  duplicated subheader validation. CDI detection bounds extraction to the declared
  ISO volume, preserves absolute data-track LBAs with a sparse logical prefix,
  and copies volume descriptors to the standard ISO location. Audio and trailing
  sectors outside the volume are omitted. Other CDI metadata layouts retain
  the existing conservative detection path. Progress counts bytes written,
  including the valid prefix before a malformed sector. Short reads and invalid
  sectors fail conversion and trigger output cleanup. Format-specific detection
  remains in each backend. The module imports `std` and
  `isocmd.backend.infra.cancellation`.
- [`decompression.cppm`](modules/isocmd/backend/converters/decoding/decompression.cppm)
  provides caller-owned DEFLATE and LZMA decoder state, zlib decoding and x86 BCJ
  decoding. The decoder implementations reside in the module, with private helpers
  unexported. It imports only `std`. DAA/GBI and UIF independently consume this
  module; neither backend imports the other. Container parsing, framing and
  vendor-specific processing remain in the respective backends.

UIF reuses LZMA decoder storage across data blocks and resets the decoder for
each independent stream. Stored and zero-filled blocks share a per-image
streaming buffer that grows to at most 1 MiB. Sequential UIF reads and writes
reuse tracked stream positions, seeking only for discontinuities while retaining
index order and last-write-wins semantics. Each LZMA chunk keeps the
range, code, input cursor and context masks local. The decoder resets the
reusable probability table for each stream. Ordinary literals use an unrolled
eight-bit loop. Validated distance-one matches use a fill. Other matches copy
disjoint spans, doubling the available prefix when a match refers to its own
output. The DEFLATE decoder looks
up prefixes of up to nine bits, falling back to canonical decoding for longer
codes. Zlib streams share immutable fixed tables. Dynamic tables and input
state remain local to each decode. The shared DEFLATE decoder uses
`std::fill_n` for distance-one matches, `std::copy_n` for non-overlapping
matches and forward byte-wise expansion for other overlapping matches.
Explicit `memcpy` and `memset` calls in DEFLATE match expansion caused
converter test failures in static musl LTO builds; the standard algorithms
passed those tests. A similar explicit `memcpy` issue was previously observed
with Alpine GCC 15.2 static LTO in the MDF converter. The underlying cause
of the DEFLATE failures has not been established. For zlib streams, the shared
decoder computes Adler-32 over the decoded bytes, reducing both sums modulo
65,521 after each batch of up to 5,552 bytes.

Output names retain the source extension as a suffix (e.g. `disc.nrg` becomes
`disc_nrg.iso`), allowing differently formatted images with the same basename to
coexist. Successful paths are collected from the dispatcher, not rediscovered
by scanning entire source directories. The output mutex protects the collection of importable
paths. The destination check and file creation are separate operations.
Callers must avoid concurrent conversions to the same target, even within
one process.

[`src/backend/converters/shared/sizeEstimation.cpp`](src/backend/converters/shared/sizeEstimation.cpp) selects format-specific
size estimators for progress accounting. NRG, UIF, B5I/BWI, CDI and PDI expose
estimators from their backends; BIN/IMG, MDF and DAA/GBI use estimators in
`shared/sizeEstimation.cpp`. Its separate module accepts one format or an explicit set of
formats. Shared byte formatting lives in `src/backend/units/size.cpp`,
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
    Verify -->|Yes| Support{CPU supports CRC-64?}
    Support -->|Yes| CRC[CRC-64 readback]
    Support -->|No| Unavailable["N/A (written, unverified)"]
    Unavailable --> Done
    Verify -->|No| Done[Successful completion]
    CRC -->|Match| Done
    CRC -->|Mismatch or error| Fail[Failure / cancellation]
```

The diagram shows the successful write path and optional verification, not every
validation, failure or cancellation branch. Silent CLI writes use `performSilent()`. Both silent and visible
writes use `buildProgressRows()` and `submitWriteTasks()` in `frontend/util/write2usb/dispatch.cpp`.

### Main components

- `device/discovery.cpp`: Linux sysfs device discovery and mounted-device checks. Enumeration and target validation share eligibility checks requiring a whole `sdX` disk, a removable attribute of `1` and USB ancestry. Enumeration uses the kernel name for ordinary device nodes and resolves aliases before validating their targets. Standalone mount checks stream the table until the first match. Batch checks reuse a snapshot of mount sources. Both share source parsing and matching.
- `device/pairValidation.cpp`: mapping validation, capacity checks and device status labels. Status labels can use a caller-supplied mount-source snapshot; mounted status takes priority over busy status.
- `frontend/tui/write2usb/monitor.cpp`: nonblocking netlink and mount-table readiness checks.
  Each check drains up to 64 messages. The filter accepts block add, remove
  and change events with a numeric USB bus component in `DEVPATH`. Discovery
  still checks removable status and device eligibility. Lost or oversized
  messages request a rescan.
- `frontend/tui/write2usb/mapping.cpp`: mapping input, confirmation and final target validation.
  The production prompt subscribes before discovery. Its 100 ms editor hook
  checks both descriptors in one nonblocking poll. `RefreshSchedule` in
  `frontend/tui/write2usb/monitor.cppm` uses the result and the steady clock to choose
  between discovery, a status update and no work. Relevant events trigger
  discovery, with a one-second rescan deadline reset after each scan.
  Without a device socket or with injected discovery, the interval is 300 ms.
  A failed poll triggers a refresh. One interrupted poll preserves the
  subscriptions. Two consecutive interruptions or any other poll error
  close both descriptors and leave the prompt on its periodic fallback.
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
  a selection. ISO mounts use nosuid and nodev. Internal Windows
  mounts also use noexec. The Windows writer skips symlinks, rejects special
  entries before wiping and resolves tools only in system bin and sbin directories.
  Both frontends compare the ISO byte count with the device
  capacity before dispatch. Writers check the opened block device against
  the selected disk sequence with `BLKGETDISKSEQ` when available. They also
  recheck confirmed capacity with BLKGETSIZE64 and include raw sector padding.
- `frontend/tui/write2usb/workflow.cpp`: interactive selection and confirmation orchestration.
- `frontend/util/write2usb/dispatch.cpp`: task submission, batch synchronization and cancellation/draining.
- `frontend/util/write2usb/screen.cpp`: per-device progress rows, screen repaint and resize handling.
- `frontend/util/write2usb/truncate.cpp`: ISO filename truncation with extension preservation and a minimum stem length.
- `iso/writer.cpp`: common `writeIsoToDevice()` entry point and raw ISO streaming. The source ISO is opened with `O_RDONLY | O_CLOEXEC`. The raw destination is opened with `O_DIRECT | O_EXCL | O_CLOEXEC`; a conflicting block-device claim causes opening to fail. The descriptor and exclusive claim are retained through writing and optional verification and released by the descriptor guard. Windows media are dispatched before this open and retain their separate multi-stage access lifecycle. Both paths hold an advisory open-file-description write lock for the operation. This serializes cooperating writers opening the same device node. Other applications and distinct device nodes can bypass that lock.
- `windows/writer.cpp`: Windows media classification, partitioning, formatting,
  mount lifecycle, copy orchestration and verification. Signature wiping opens the
  target with `O_RDWR | O_EXCL | O_CLOEXEC` and fails before wiping if the
  exclusive claim cannot be acquired. The probe and descriptor are released
  before partitioning with `parted`; the claim does not span the entire Windows
  writing workflow. Each partitioning and formatting attempt rechecks the
  whole device before spawning the helper. A physical swap after a check and
  before the helper opens its path remains possible.
  The Windows writer enumerates files before wiping the target.
- `windows/engine.cpp`: actual file and directory copy engine, buffered
  and direct I/O, alignment, short-write recovery and exact-length finalization.
- `iso/detection.cpp`: ISO 9660 and UDF descriptor checks and Windows media detection.
- `support/checksum.cpp`: shared checksum verification; aligned I/O buffers are implemented in the `support/alignedBuffer.cppm` module interface.
- `state/`: USB task state, transfer telemetry and asynchronous drain management.
- `frontend/tui/write2usb/guards.cpp`: terminal state guards.

### Module interfaces

Under `modules/isocmd/backend/write2usb/`, `modules/isocmd/frontend/util/write2usb/` and `modules/isocmd/frontend/tui/write2usb/`, the public interfaces are organized by
responsibility:

- `iso/writer.cppm`: common writer entry point.
- `support/alignedBuffer.cppm` and `support/checksum.cppm`: aligned I/O and checksum verification.
- `state/draining.cppm` and `state/telemetry.cppm`: drain lifecycle and transfer telemetry.
- `frontend/tui/write2usb/guards.cppm`: terminal state guards.
- `iso/detection.cppm`: ISO format detection.
- `windows/`: Windows writer and writer engine.
- `device/discovery.cppm`: device discovery and device information.
- `frontend/tui/write2usb/monitor.cppm`: USB block event filtering and mount change notifications.
- `device/pairValidation.cppm`: mapping and device validation, including status-label overloads for standalone checks and shared mount snapshots. Defines `UsbValidationError` and `UsbValidationRecord` for deferred rendering of mapping, eligibility and capacity failures. CLI/TUI consumers render records through the shared frontend diagnostic module, which also owns themed validation printing.
- `state/task.cppm`: USB task identity, settings, progress state and batch
  synchronization and cancellation contracts.
- `frontend/util/write2usb/screen.cppm`: progress screen interface and lifecycle.
- `frontend/util/write2usb/truncate.cppm`: USB filename shortening.
- `frontend/util/write2usb/dispatch.cppm`: Shared USB batch execution; interactive entry point is in `frontend/tui/write2usb/workflow.cppm`.
- `frontend/tui/write2usb/mapping.cppm`: device mapping, confirmation and final target revalidation through `collectDeviceMappings()`.

Module names follow these paths (for example,
`isocmd.backend.write2usb.device.discovery` and `isocmd.backend.write2usb.device.pairValidation`).
Each implementation unit implicitly imports its own primary interface through
its module declaration. The raw and Windows writers both use
`isocmd.backend.write2usb.support.alignedBuffer` for chunk I/O. It tracks the high-water
mark across short-write retries. The raw writer seeks back to the start of
the chunk on an unaligned retry. Windows file copies use positional writes.

### Raw and Windows write paths

The initial image check reads descriptor headers starting at sector 16
and ending no later than sector 23. Windows detection additionally requires
an accepted descriptor at sector 16 itself. It looks for both `boot.wim`
and `bootmgr` within the first 8 MiB using case-insensitive Shift-And matching
in ASCII and both UTF-16 byte orders. An SSE2 scan skips 16-byte blocks with
no `B` or `b` in either the current or preceding block, retaining a possible
leading UTF-16BE zero. A valid image that misses this heuristic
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

Optional CRC-64/ECMA-182 verification is implemented in `support/checksum.cpp`.
The checksum folds complete 64-byte blocks across four independent 128-bit
lanes, merges them and reduces the result once per complete-block run.
Remaining words and bytes use carry-less multiplication and polynomial reduction.
The implementation is single-threaded per update and requires an x86-64 CPU
with PCLMULQDQ and SSSE3 support; there is no software fallback.
Both writers check CPU support before accumulating checksums.
Unsupported CPUs still complete writing and flushing; requested verification
is then skipped with N/A status without reading back data. N/A is a per-row
status only; the summary retains the ordinary Written and Verified counts.
Raw verification checks the written sector range, including final padding;
Windows verification checks copied files after flushing and read-only remounting.
`writeCompleted` means the write and final flush succeeded; `completed` also
requires successful verification when requested and available. Write speed excludes readback.

## 8. Concurrency, cancellation and resource ownership

[`modules/isocmd/backend/threadpool/threadpool.cppm`](modules/isocmd/backend/threadpool/threadpool.cppm)
and [`src/backend/threadpool/threadpool.cpp`](src/backend/threadpool/threadpool.cpp) define the
reusable `ThreadPool` and shared static pool. The separate `isocmd.backend.threadpool.threadCaps` module owns worker concurrency limits. `enqueue()` returns the future of a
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
| Worker wakeups | Workers snapshot a 32-bit notification counter before checking the packed state. Submissions signal one worker only while the previous active and pending counts total less than the limit. Resize and retirement wake all workers. Shutdown sets a dedicated bit in the counter. Idle observers wait separately on the packed state. |
| Claim | A single CAS transfers one pending credit to active without changing the stop bit or worker limit; it cannot claim above that limit. Credits are aggregate, not tied to particular nodes. |
| Completion | Release the active credit after invocation; notify idle waiters on the transition to zero pending and active credits. |
| Idle | A snapshot, not a barrier against future submissions. Never wait for global idle from a pool worker. |
| Resize | The lifecycle mutex serializes resizing, retired-worker cleanup and shutdown. The limit is published in the packed state and excess workers retire between tasks. Queue and pool identity remain stable. Growth starts missing workers before publishing the new limit. |
| Shutdown | The owner stops and joins producers before shutdown. Shutdown joins workers and abandons queued jobs. Abandoned futures report `broken_promise`. No submission after shutdown. |
| Queue reclamation | Hazard publication, root validation, unlink and reclamation scans use sequential consistency. Do not weaken these operations independently. Slot ownership protects retired lists; slots remain linked until teardown. |
| Borrowed data | Declare `WorkerGroup` after captured state; keep the pool alive through group destruction. Do not wait on same-pool work from a worker if progress depends on available workers. |

Initial thread creation failure stops and joins any workers already created
before propagating the exception. Failed growth preserves the previous limit;
partially started excess workers retire. The owner joins retired workers before
resizing and after the user dismisses a cap update or a reset that changed
the cap. Workers still finishing jobs are skipped. Remaining handles are
joined before slot reuse or at shutdown. The lifecycle mutex is separate from the
worker slot mutex so retiring workers can finish while the owner joins them.
Normal claims and submissions do not take the lifecycle mutex. A resize that
loses the race with shutdown throws `std::logic_error`. Repeated shutdown is
safe. Lifecycle calls must come from outside the worker pool.

### Operation scheduling and shared state

The combined thread cap limits the size of the shared pool, bounded by the
reported hardware concurrency (at least two before applying the cap).
Editing or resetting it updates the live pool without cancelling jobs or
waiting for excess active workers to finish. Operation-specific
settings in `src/backend/config/setup.cpp` guide scheduling. Interactive
controllers can submit more jobs than the configured operation cap. For example,
interactive conversion submits at least two jobs, mount batches use chunks
of at most 100 entries, and copy or move batches assign the largest filename groups first to the
least loaded chunk using the sizes collected for progress. Equal filenames
stay together. CLI conversion uses the minimum of the task count, conversion
cap and pool size, without the interactive two-job minimum.
USB streaming, progress rendering and background imports also use dedicated threads.

Declare each `WorkerGroup<Result>` after the state its workers borrow. Destruction and
`wait()` wait for outstanding jobs without propagating worker exceptions.
`collect()` retrieves results in submission order and propagates errors.

Ordinary list sorts share one worker limit in either display mode. Before each sort or merge
round, the caller reserves available slots. Workers claim chunks dynamically
and the caller releases the slots after the group drains, including on errors.
For filename-only toggles, `src/frontend/tui/list/resort.cpp` starts one coordinator
thread per nonempty cache (the ISO list and up to eight image caches). Each
coordinator locks its cache and submits sort and merge jobs to the shared pool.
The sort setting influences chunk size, but these jobs bypass the ordinary
sort slot limit. The caller joins the coordinators before repainting.
Database cleanup and both filter projections share the contiguous partitioner in `processChunks()`.

Both interfaces limit each USB batch to one job per effective pool worker.
Each ISO-to-device pair counts separately. The TUI first rejects selections
that cannot fit, then checks the validated pair count before confirmation.
An oversized mapping returns to the editor with the input preserved.

The USB writer shares task submission and progress initialization across
silent and visible runs. Silent runs retain argument order and wait for every
job. Visible runs sort indices by natural filename order, then by device
path and original position. They construct rows in that order before submitting
tasks. Row addresses stay fixed while workers or drain threads use them.

Important shared-state contracts:

- Ordinary operation cancellation uses `GlobalState::g_operationCancelled`.
  `observeCancellation()` records whether an individual operation actually saw
  the stop request. Distinguish cancellation from failure, skip and success.
- `VerboseResultStore` in `ops.shared.results` owns shared results and their mutex;
  `IsoListStore` in `database.isoList` owns the ISO list and its mutex.
  ISO list views retain stable vector identity for pending selections; borrowed
  mutable access is restricted by the existing lock or quiescent-phase contract.
  Result publication uses the existing batched locking; result views are read
  after workers finish. `setup.cpp` keeps the cached path and values together
  in private storage behind the `ConfigCache` namespace,
  with read-only views and explicit updates on the settings thread.
  Image cache mutexes belong to their corresponding `ImageCacheStore` entries.
  `RefreshState` coordinates background refreshes through atomic state,
  the import condition variable and shared ownership. Completion publication holds
  only `importMutex` (wait predicate), independently of terminal output.
  List rendering uses bounded blocks under `printMutex`; the watcher requests
  a refresh after completion to retire the synchronization banner;
  exit publishes the monitor stop under `importMutex` and notifies waiters.
  The import coordinator alone publishes actual completion. Exit joins background
  producers and USB drain coordinators before stopping the shared pool.
  Background import workers claim the next available scan group after finishing
  their current group. The coordinator also processes scan groups and joins
  all workers before saving results and signaling completion.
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

The native editor (`src/frontend/util/editor/`) and its module interfaces
(`modules/isocmd/frontend/util/editor/`) supply `editLine()` via
`isocmd.frontend.util.editor.lineEditor`. It returns an optional string, distinguishing a
submitted empty line from EOF. The editor owns per-prompt text/cursor state;
application controllers install context-specific hooks and bindings, including
through `isocmd.frontend.util.editor.bindings.confirmation`. These hooks
are UI-thread-owned and guards restore them on exit. See the detailed
[native editor architecture](src/frontend/util/editor/README.md).

`isocmd.frontend.util.terminal.resizeChannel` owns the signal notification pipes. Each screen type
has a distinct handler so nested screens can forward resize notifications.
List, pause and ordinary editor prompts reuse their respective descriptors. Pause preserves its own signal
mask and interruptible wait. The USB relay uses a blocking reader and separate
notification bytes for cancellation and resizing.

The `hotkeys` module handles binding registration and pending
text restoration. The `completion` module owns candidates, completion
pagination and repainting. It binds Tab and Ctrl+L for completion prompts
and asks `hotkeys` to prepare retained text. The search prompt
guard in `src/frontend/tui/search/prompts.cpp` restores the previous editor state.

The generic UI in `src/frontend/util/` handles shared output and terminal
resizing, synchronized output, operation progress and verbose results. The USB
writer has specialized rendering and telemetry because each device has an
independent progress row and verification phase. The shared batch progress bar
uses the greater of task-outcome and byte progress, capped at 99% until the final
report confirms all tasks have been accounted for without interruption.
Failed or skipped batches report actual processed bytes and average speed;
interrupted reports retain actual counters. The renderer polls terminal input
only when stdin is a TTY, retiring unavailable descriptors and retaining the
100 ms timed update when redirected input is at EOF.
Elapsed-time measurements,
including transfer rates and stall detection, use `std::chrono::steady_clock`
to avoid wall-clock jumps. Both renderers use
`isocmd.backend.units.speed` (`src/backend/units/speed.cpp`) for one-decimal transfer rates: kB/s below
0.1 MB/s, GB/s above 999 MB/s, and MB/s otherwise, with decimal (1000-based)
scaling. Internal telemetry remains in MiB/s. File sizes, device capacities and
database usage use `isocmd.backend.units.size` (`src/backend/units/size.cpp`) for binary (1024-based) units.
Ordinary sizes and device capacities scale automatically from B through EiB
with two decimal places and a space before the unit. Database capacities show exact B below 1024 bytes
and rounded KiB otherwise, without decimals and with a space before the unit. Processed/total sizes and database usage use a spaced slash separator (` / `). Capacity checks remain byte-based.
USB speeds are right-aligned using the widest combined status and speed field in each frame, with a minimum
of one separating space. Shared UTF-8 code-point counting,
ANSI CSI width measurement, clipping and list-row fitting live in
`isocmd.frontend.util.terminal.textWidth` (`src/frontend/util/terminal/textWidth.cpp`), used directly by list,
ordinary progress and USB rendering. Widths remain code-point approximations,
not grapheme or terminal-cell measurements.

`clippedPrefix()` returns a `ClippedLine` containing a borrowed view of the
retained text and its visible width in one pass. ANSI CSI sequences occupy
zero columns. Keep the source buffer alive and unchanged until the view has
been consumed. Use `clipToWidth()` when the caller needs an owning copy.
USB progress and confirmation screens record the returned widths for resize
handling without scanning the clipped rows again.

List frames estimate row storage from the active colors and index widths.
Rows borrow paths during rendering and use an escaped copy when the path
contains ASCII control bytes. ISO and image rows showing directories skip
width measurement when there is no width limit, or when they have no source
badge and their byte count plus the visible prefix fits.
ISO and image lists skip the final width scan when the index, filename and
fitted directory are known to fit. When clipping is needed, `fitRowToWidth()`
stops at the first excess column and replaces the last fitting character
with an ellipsis.

`isocmd.frontend.util.terminal.size` retains terminal size
queries and prompt-header extraction. USB filename truncation lives in
`isocmd.frontend.util.write2usb.truncate`. Keep list/preview, report and
prompt repaints inside a single nesting-aware `SyncOutput` scope. Construct
buffered progress and USB frames before opening the scope; overwrite progress
rows before clearing their tails. Do not retain a synchronized frame while
waiting for input.

Result publication and label rendering are described in
[Results and diagnostics](#results-and-diagnostics).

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
| CLI syntax or exit status | `src/frontend/cli/automation.cpp` and action handler | `make test-unit`; action-specific suites |
| Selection, filtering or sorting | `src/frontend/tui/selection/`, `src/backend/filter/`, `src/backend/text/sort.cpp`, `src/frontend/tui/list/resort.cpp` | Unit and integration |
| File operations or database updates | `src/frontend/tui/ops/cpMvRm/workflow.cpp`, `src/backend/ops/`, `src/backend/database/` | Unit and integration; privileged for mounts and ownership |
| Image compatibility | `src/backend/ops/convert.cpp`, `src/backend/converters/`, size estimation helpers | Converter suite; real-image comparisons |
| USB validation or writing | `src/backend/write2usb/device/`, `iso/writer.cpp`, `windows/` and shared checksum/aligned I/O within the USB subsystem | Unit, integration and privileged |
| Cancellation or progress | Operation batch controller, `infra/cancellation.cppm`, UI reporting | Unit and integration; relevant privileged tests |
| Native input or terminal behavior | `src/frontend/util/editor/`, `src/frontend/util/terminal/`, `src/frontend/util/prompts/` | Native editor PTY and integration |
| Configuration or build behavior | `src/backend/config/`, `Makefile` | Unit and affected build variants |

Prefer small changes within the responsible subsystem. Trace the interactive
and CLI callers of a shared backend, preserve cancellation and cleanup behavior,
and add a regression test for the changed contract. For conversion and USB
changes, validate the actual output bytes as well as the reported status.
