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
but have separate input validation, batch orchestration and presentation paths.
There is no separate GUI, service, plugin runtime or converter subprocess per image.

```mermaid
flowchart TD
    Main[app/main.cpp] --> Menu[Interactive menus]
    Main --> CLI[cmd/ CLI handlers]
    Menu --> Select[select/ selection sessions]
    Menu --> Search[search/ discovery]
    Select --> Proc[proc/ batch processing]
    Select --> USB[USB mapping and execution]
    Select --> Filter[filter/ list filtering]
    Search --> DB[database/ persistence]
    Proc --> Ops[ops/ operation backends]
    CLI --> Ops
    CLI --> USB
    Ops --> Conv[converters/ image extraction]
    Proc --> DB
    CLI --> DB
    USB --> Writer[Raw / Windows writer]
    Proc --> Pool[threadpool/ workers]
    CLI --> Pool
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
while their implementations are in `src/`. A module name generally follows its
interface path: `isocmd.ops.mount` is declared in
[`modules/isocmd/ops/mount.cppm`](modules/isocmd/ops/mount.cppm) and implemented in
[`src/ops/mount.cpp`](src/ops/mount.cpp).

| Directory | Responsibility |
| --- | --- |
| [`modules/isocmd/`](modules/isocmd/) | Named C++ module interfaces, exported types, shared declarations and selected inline implementations. |
| [`src/app/`](src/app/) | Program startup, menus, interactive lifecycle and shutdown. |
| [`src/cmd/`](src/cmd/) | CLI argument parsing, action dispatch, batch handlers and exit status. |
| [`src/select/`](src/select/) | Interactive ISO and image selection sessions, staged selections and list state. |
| [`src/proc/`](src/proc/) | Selection tokenization, batch scheduling, progress accounting and operation follow-up. |
| [`src/ops/`](src/ops/) | Mounting, unmounting, copying, moving, deleting and conversion dispatch. |
| [`src/converters/`](src/converters/) | Format-specific native disk-image conversion implementations; shared decoder and sector extraction implementations reside in named modules. |
| [`src/search/`](src/search/) | Directory traversal, ISO discovery and legacy image discovery. |
| [`src/database/`](src/database/) | Persistent ISO list, cleanup, imports and background refresh. |
| [`src/filter/`](src/filter/) | Query parsing, matching, filtered list synchronization and live preview. |
| [`src/input/`](src/input/) | Native line editor, completion, history, signal and terminal handling. |
| [`src/ui/`](src/ui/) | Shared list rendering, pagination, themes, progress bars and verbose results. |
| [`src/write2usb/`](src/write2usb/) | Device discovery, mapping, USB execution, telemetry, raw and Windows writers. |
| [`src/threadpool/`](src/threadpool/) | Reusable worker pool, task queue and completion machinery. |
| [`src/settings/`](src/settings/) | Configuration defaults, loading, validation and interactive settings. |
| [`src/util/`](src/util/) | Natural sorting, string handling, size calculation and ownership helpers. |
| [`modules/isocmd/core/`](modules/isocmd/core/) | Shared paths, caches, UI state, mutexes, cancellation and thread limits. |
| [`modules/isocmd/platform/posix.cppm`](modules/isocmd/platform/posix.cppm) | Linux/POSIX types, constants and direct libc declarations. |
| [`tests/`](tests/) | Native C++ regression tests and shell runners. |

### Module conventions

- Use `import std;` for the C++ standard library and import the project modules
  that supply the required declarations.
- Interface units use `export module isocmd.…;`. Many exported declarations
  use `export extern "C++"` to retain compatibility with definitions in ordinary
  `.cpp` translation units.
- Not every implementation file has a corresponding interface file. Related
  implementations can share a module interface, such as the conversion backends.
- Prefer the existing POSIX module for native Linux APIs. Its libc declarations
  preserve native ABI and allow test-only linker wrapping of system calls.
  Specialized library headers (e.g. libmount) remain in the relevant implementation.

## 3. Application lifecycle and execution paths

Start with [`src/app/main.cpp`](src/app/main.cpp). It initializes the locale and
loads configuration before deciding which mode to execute.

### Interactive mode

With no arguments, `main()` prepares caches, keybindings and signal handling,
acquires the interactive advisory lock (`/tmp/isocmd.lock`), optionally starts a
background database import and enters the main menu.

[`src/app/menu.cpp`](src/app/menu.cpp) routes the user to ISO management, legacy
image conversion, database refresh or settings. The selection controllers in
`selectIso.cpp` and `selectImage.cpp` maintain the active list, filtering,
pagination and pending selections. They dispatch selected entries to the relevant
batch processor or the USB writer interface.

### Non-interactive mode

`handleMountUmountConvertWriteCommands()` in
[`src/cmd/cmdAutomation.cpp`](src/cmd/cmdAutomation.cpp) parses arguments into
`ParsedArgs` and dispatches to `handleMount()`, `handleUmount()`,
`handleConvert()` or `handleWriteUsb()`. Their implementations are in the
corresponding `cmdAutomation*.cpp` files. CLI execution returns before interactive
menu initialization and does not acquire the interactive single-instance lock.
The CLI has its own validation, progress/silent output and exit-code handling.
Copy, move and delete are interactive operations, not CLI actions.

### Operation entry points

| Operation | Interactive entry point | Shared backend |
| --- | --- | --- |
| Mount / unmount | `processInputForMountOrUmount()` (`proc/processMountInput.cpp`) | `mountIsoFiles()` / `unmountISO()` |
| Copy / move / delete | `processInputForCpMvRm()` (`proc/processInput.cpp`) | `handleIsoFileOperation()` and `ops/cp.cpp`, `mv.cpp`, `rm.cpp` |
| Convert to ISO | `processInputForConversions()` (`proc/processConversions.cpp`) | `convertToISO()` |
| Write to USB | `writeToUsb()` (`write2usb/ui/write2usbExecution.cpp`) | `writeIsoToDevice()` |

The `src/proc/` controllers generally resolve selection tokens, group or distribute
jobs, schedule workers, track completion and publish results. CLI handlers perform
analogous orchestration from filesystem paths rather than interactive list indices.

At shutdown the interactive application stops the static pool and background
work, joins outstanding threads and USB drain tasks, restores terminal output
formatting and releases the lock. See `cleanupAndExit()` in `main.cpp`.

## 4. Discovery, database and list state

The persistent database is a newline-separated list of ISO paths, not a relational
database. Paths are derived from `HOME` and declared in
[`modules/isocmd/core/paths.cppm`](modules/isocmd/core/paths.cppm).

- Database: `~/.local/share/isocmd/database/iso_commander_database.txt`
- Configuration: `~/.config/isocmd/config`
- Scan-path history and filter history reside in the database directory.

[`src/search/searchIso.cpp`](src/search/searchIso.cpp) handles ISO discovery and
manual refresh. [`src/database/isoDatabaseOps.cpp`](src/database/isoDatabaseOps.cpp)
loads, saves and removes stale database entries using locking and temporary-file
replacement. `isoBackgroundImport.cpp` handles optional automatic import from
stored search paths.

Legacy-image discovery uses [`src/search/searchImage.cpp`](src/search/searchImage.cpp)
and format-specific in-memory caches declared in `isocmd.core.caches`.
These are distinct from the persistent ISO database. Successful conversion output
paths are passed back to the batch controller for database import; CLI conversion
calls `saveToDatabase()` directly. Interactive copy/move processing also supplies
successful destination paths for database updates.

`GlobalState::globalIsoFileList` is the in-memory ISO list. `RefreshState` carries
shared refresh coordination, path-based pending selections and list-view state.
The interactive entry point owns a shared `RefreshState` and passes it through
menus, selectors and workers. Deferred redraw requests and their suppression,
active-screen flags and the filtering indicator are session-owned atomics;
workers retain the session and never access the terminal. `RefreshHookScope`
binds the native editor's function-pointer callback to the active session on
the editor thread, restoring the previous binding on exit. The staged paths
and their borrowed source list are reset by a selection scope guard. Preview
rendering uses a per-call unpaginated option and does not temporarily change
the configured page size or the committed filter stack. Process-wide settings,
cache invalidation and cancellation remain shared intentionally.

The selection and filter code preserves the relationship between the displayed list
and the underlying paths as lists are refreshed or reordered. Staged selections
must not silently change targets when displayed indices change.

Natural sorting lives in `src/util/naturalSort.cpp`; filtering is split into
query parsing/matching, synchronization and preview in `src/filter/`. Keep these
independent of destructive operation logic.

## 5. Mounting and filesystem operations

[`src/ops/mount.cpp`](src/ops/mount.cpp) detects supported image layouts, determines
filesystem/mount parameters, checks existing mounts and performs the actual mount
using libmount. Mount targets are created under `/mnt/ISOs/`, with a deterministic
path-derived suffix to distinguish identical filenames. `ops/umount.cpp` handles
unmounting and mount-directory cleanup.

[`src/ops/cpMvRm.cpp`](src/ops/cpMvRm.cpp) contains destination prompting and
validation, common dispatch and verbose result reporting. The actual copy, move
and removal implementations are separated into `cp.cpp`, `mv.cpp` and `rm.cpp`.
Copying uses temporary output and finalization; cancellation and errors must not
be reported as successful copies. Use filesystem paths rather than string
concatenation when constructing destination paths.

Mount, unmount and USB writing require root privileges. Ordinary ISO discovery,
conversion and permitted file operations do not inherently require root.

## 6. Conversion pipeline

[`isocmd.ops.convert`](modules/isocmd/ops/convert.cppm) exports the common
conversion interface, including `convertToISO()`, `ConversionMode`,
`ConversionBatchData`, backend entry points and selected size estimators.
[`src/ops/convert.cpp`](src/ops/convert.cpp) implements batch dispatch, input
validation, output naming, existing-destination checks, outcome reporting and
incomplete-output cleanup after failed or cancelled conversions where applicable.
The interactive and CLI controllers schedule conversion work and collect successful
output paths for database import.

| **Input formats** | **Backend implementation** |
| ----------------- | -------------------------- |
| BIN / IMG / CCD (raw data, not textual descriptors) | [`ccd2iso.cpp`](src/converters/ccd2iso.cpp) |
| MDF | [`mdf2iso.cpp`](src/converters/mdf2iso.cpp) |
| NRG | [`nrg2iso.cpp`](src/converters/nrg2iso.cpp) |
| DAA / GBI | [`daa2iso.cpp`](src/converters/daa2iso.cpp) |
| UIF | [`uif2iso.cpp`](src/converters/uif2iso.cpp) |
| B5I / BWI | [`b5i2iso.cpp`](src/converters/b5i2iso.cpp) |
| CDI | [`cdi2iso.cpp`](src/converters/cdi2iso.cpp) |
| PDI | [`pdi2iso.cpp`](src/converters/pdi2iso.cpp) |

The CCD, MDF and DAA named modules contain format-specific declarations and
types. Each backend has its own source file, but the hybrid unity build may
combine source files into a single translation unit.

Two named modules contain reusable implementations:

- [`legacySectorShared.cppm`](modules/isocmd/converters/legacySectorShared.cppm)
  provides common sector layout and filesystem validation, output-size estimation
  and cancellation-aware extraction for B5I/BWI, CDI and PDI. Format-specific
  detection remains in each backend. The module imports `std` and
  `isocmd.core.cancellation`.
- [`decompressionShared.cppm`](modules/isocmd/converters/decompressionShared.cppm)
  provides caller-owned DEFLATE and LZMA decoder state, zlib decoding and x86 BCJ
  decoding. The decoder implementations reside in the module, with private helpers
  unexported. It imports only `std`. DAA/GBI and UIF independently consume this
  module; neither backend imports the other. Container parsing, framing and
  vendor-specific processing remain in the respective backends.

Output names retain the source extension as a suffix (e.g. `disc.nrg` becomes
`disc_nrg.iso`), allowing differently formatted images with the same basename to
coexist. Successful paths are collected from the dispatcher, not rediscovered
by scanning entire source directories. The existing-output check is not an
atomic destination reservation or a cross-process locking guarantee.

[`src/util/sizeSpeedCalc.cpp`](src/util/sizeSpeedCalc.cpp) selects format-specific
size estimators for progress accounting. NRG, UIF, B5I/BWI, CDI and PDI expose
estimators from their backends; BIN/IMG/CCD, MDF and DAA/GBI use estimators in
`sizeSpeedCalc.cpp`.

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
    CLI[w2usb CLI] --> Execute
    CLI -->|Silent execution| Entry
    Execute --> Entry[writeIsoToDevice]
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
validation, failure or cancellation branch. The silent CLI has its own task
execution path but calls the same writer entry point.

### Main components

- `ui/write2usbDeviceDiscovery.cpp`: Linux sysfs device discovery and mounted-device checks.
- `ui/write2usbChecks.cpp`: mapping validation and capacity checks.
- `ui/write2usbUI.cpp`: interactive mapping, confirmation and error presentation.
- `ui/write2usbExecution.cpp`: task submission, batch synchronization and cancellation/draining.
- `ui/write2usbScreen.cpp`: per-device progress rows, screen repaint and resize handling.
- `writer/write2usb.cpp`: common `writeIsoToDevice()` entry point and raw ISO streaming.
- `windows/windowsWriter.cpp`: Windows media classification, partitioning, formatting,
  mount lifecycle, copy orchestration and verification.
- `windows/windowsWriterEngine.cpp`: actual file and directory copy engine, buffered
  and direct I/O, alignment, short-write recovery and exact-length finalization.
- `util/`: media detection, checksum, telemetry, aligned buffers, terminal guards
  and asynchronous drain state.

### Raw and Windows write paths

The raw writer uses two sector-aligned buffers (nominally 4 MiB each), a reader
thread and direct writes to the target device. It pads the final sector when
needed and flushes the device before success. Boot compatibility is inherited
from the source image.

Windows installation media is handled by the dedicated Windows writer: GPT,
FAT32 ESP (1–1025 MiB) and NTFS data partition (1025 MiB to end). Supported
FAT-only Windows media (such as supported Windows PE images) uses a single FAT32
partition. The presence of `sources/install.wim` or `sources/install.esd` in the
mounted source selects the two-partition layout. In that layout, `efi/`, `boot/`
and `sources/boot.wim` go to the ESP; other entries go to NTFS. Windows writes default to buffered I/O, with a
configurable direct-I/O mode. Partitioning/formatting uses external system tools;
mounting and filesystem flushing are handled by the writer.

Optional CRC-64/ECMA-182 verification is implemented in `util/checksum.cpp`.
Raw verification checks the written sector range, including final padding;
Windows verification checks copied files after flushing and read-only remounting.
`writeCompleted` means the write and final flush succeeded; `completed` also
requires successful verification when requested. Write speed excludes readback.

## 8. Concurrency, cancellation and resource ownership

[`modules/isocmd/threadpool/threadpool.cppm`](modules/isocmd/threadpool/threadpool.cppm)
and [`src/threadpool/threadpool.cpp`](src/threadpool/threadpool.cpp) define the
reusable `ThreadPool` and shared static pool. `enqueue()` returns a future.
Concurrency is bounded by the combined pool limit and operation-specific caps
loaded from configuration (`src/settings/setupOptions.cpp`). Not every subsystem
uses only this pool: USB streaming, progress rendering and background imports
also coordinate dedicated threads.

Important shared-state contracts:

- Ordinary operation cancellation uses `GlobalState::g_operationCancelled`.
  `observeCancellation()` records whether an individual operation actually saw
  the stop request. Distinguish cancellation from failure, skip and success.
- `GlobalMutexes` protects shared result sets, lists and caches.
  `RefreshState` coordinates background refreshes through atomic state,
  worker/import condition variables and shared ownership.
  Editor callback bindings are confined to the editor thread.
- USB execution uses a latched batch `std::stop_source` in `WriteSync` and
  `std::stop_token` in each `ProgressInfo` row. Identity/settings are initialized
  before dispatch; workers update atomic telemetry. Active rows must not move.
- USB cancellation may return control to the UI before all workers finish.
  Keep their progress and synchronization objects alive through shared ownership
  and the drain manager (`util/drainingState.cpp`). Never capture short-lived
  stack references in tasks that can outlive their caller.
- Preserve scope-bound cleanup for descriptors, mounts, allocated buffers,
  threads, keybindings and terminal settings. A stop request is not proof
  that cleanup has already finished.

## 9. Terminal input and presentation

The native editor (`src/input/editor/`) supplies `editLine()` via
`isocmd.input.lineEditor`. It returns an optional string, distinguishing a
submitted empty line from EOF. The editor owns per-prompt text/cursor state;
application controllers install context-specific hooks and bindings. These hooks
are UI-thread-owned and guards restore them on exit. See the detailed
[native editor architecture](src/input/editor/README.md).

The generic UI in `src/ui/` handles list output, pagination, themes, terminal
resizing, synchronized output, operation progress and verbose results. The USB
writer has specialized rendering and telemetry because each device has an
independent progress row and verification phase. Keep list/preview, report and
prompt repaints inside a single nesting-aware `SyncOutput` scope. Construct
buffered progress and USB frames before opening the scope; overwrite progress
rows before clearing their tails. Do not retain a synchronized frame while
waiting for input.

When changing presentation, keep rendering separate from actual operation
outcomes. Completed, skipped, failed and cancelled records must match the final
counters, including interrupted batches. A skipped item is not a successful
operation. Review both CLI and interactive reporting when changing shared results.

## 10. Building and testing

The [Makefile](Makefile) requires GCC 15+ and libstdc++'s C++23 standard library
module. It manages module compilation dependencies, a persistent `std` module
cache (`.std-cache/`), variant-specific build directories and unity compilation.
Normal builds are optimized with LTO. The dynamic executable is `isocmd`; a
static build produces `isocmd_static` and requires the appropriate static libraries.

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

`SANITIZE=1` enables AddressSanitizer; `SANITIZE=2` enables ThreadSanitizer.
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
| CLI syntax or exit status | `src/cmd/cmdAutomation.cpp` and action handler | `make test-unit`; action-specific suites |
| Selection, filtering or sorting | `src/select/`, `src/filter/`, `src/util/naturalSort.cpp` | Unit and integration |
| File operations or database updates | `src/proc/processInput.cpp`, `src/ops/`, `src/database/` | Unit and integration; privileged for mounts |
| Image compatibility | `src/ops/convert.cpp`, `src/converters/`, size estimation helpers | Converter suite; real-image comparisons |
| USB validation or writing | `src/write2usb/ui/`, `writer/`, `windows/` within the USB subsystem | Unit, integration and privileged |
| Cancellation or progress | Operation batch controller, `core/cancellation.cppm`, UI reporting | Unit and integration; relevant privileged tests |
| Native input or terminal behavior | `src/input/editor/`, `src/input/signalsAndTermios.cpp`, `src/ui/` | Native editor PTY and integration |
| Configuration or build behavior | `src/settings/`, `Makefile` | Unit and affected build variants |

Prefer small changes within the responsible subsystem. Trace the interactive
and CLI callers of a shared backend, preserve cancellation and cleanup behavior,
and add a regression test for the changed contract. For conversion and USB
changes, validate the actual output bytes as well as the reported status.
