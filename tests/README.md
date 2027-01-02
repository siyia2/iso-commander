# ISO Commander regression tests

The tests use production C++ modules and object files. The unit, converter and integration
executables exclude the application's `main.cpp`; the menu test builds a separate
copy of that entry point with a private sandbox lock instead of `/tmp/isocmd.lock`.
No Python or external C++ test framework is required. Normal builds do not
compile test sources. The usual GCC 15+ and project dependencies apply.

## CLI tests

The C++ runner in `tests/cli/` launches the actual application with a vector of
arguments, a 30-second timeout and separate output files for each process.
It keeps raw bytes for failure reports and silence checks. Text assertions use
copies with ANSI sequences and editor delimiters removed and carriage returns
converted to newlines. The runner checks exit codes and sanitizer reports
before checking output, converted files and database contents.

Use `make test-unit` for parser, permission and import cases, or
`make test-converters` for conversion and concurrent registration cases.
Both targets build `isocmd-cli-tests` and pass it to the shell runner alongside
the backend test executable and the application. The scripts set up an isolated
environment, run backend tests and prepare fixtures.
The privileged runner stages the same C++ executable for validation, mount and
USB assertions. Shell scripts own the namespace, loop setup, PTY and cleanup.

## Running

```sh
make test-unit             # unit tests and CLI behavioral tests
make test-converters       # converter backend and CLI dispatch tests
make test-integration      # unprivileged filesystem, cancellation, writer, import and PTY tests
make test-unit SANITIZE=1       # AddressSanitizer
make test-unit SANITIZE=2       # ThreadSanitizer
make test-unit SANITIZE=3       # UndefinedBehaviorSanitizer (fail-fast)
make test-converters SANITIZE=1 # AddressSanitizer (including leak detection)
make test-converters SANITIZE=2 # ThreadSanitizer
make test-converters SANITIZE=3 # UndefinedBehaviorSanitizer
make test-integration SANITIZE=1
make test-integration SANITIZE=2
make test-integration SANITIZE=3
make test-unit FAST=1
make test-unit STATIC=1         # requires the project's static libraries
```

Run these as a regular user. The PTY integration tests use native C++ and
Linux terminal/process APIs (`forkpty`, `poll`, `ioctl`, `waitpid`). The
integration executable links the system `libutil` for PTY support. Runners
use GNU coreutils `timeout`, `realpath` and `mktemp`. Do not run separate make
invocations concurrently in the same build variant.

PTY assertion failures show a sanitized preview of up to 30 nonempty,
consecutively deduplicated lines (240 bytes per line before truncation).
The full captured bytes are saved in a private `/tmp/isocmd-pty-*` file,
which survives sandbox cleanup; remove these logs after debugging. The
preview does not change the raw bytes used by assertions.

### Image converters

`make test-converters` runs the byte-exact converter regression tests and the
`c2iso` CLI dispatch tests in a private sandbox. The worker test checks mixed-case BIN and IMG labels, output bytes, shared counters and silent retries.
Discovery cases cover grouped
root errors, explicit descendants, depth limits and symlink exclusion. These tests are not run by
`make test-unit`, which covers CLI parsing, permissions and the `import` command.
Import cases exercise depth, deduplication, rejected file links, explicit directory links, skipped nested links, silent mode, partial
imports, grouped traversal errors, explicit descendants, history isolation,
stale paths and database failures. Import tests check exact summary spacing,
including zero-count summaries for invalid operands and failed traversal,
and warning grouping and silent output. The
CLI parser tests reject all 11 format flags before the action, after paths,
and for actions other than `c2iso`, and reject `--ccd` as unknown. Conversion dispatch tests cover combined
and duplicate flags, case-insensitive extensions, depth limits, silent mode,
explicit excluded operands, no matching formats, byte-exact selected outputs
and database registration. Eight independent silent CLI conversions sharing
one sandbox HOME check exact output bytes, preservation of existing database
entries, deduplication of a shared skipped output and persistent writer-lock
creation. The converter suite reuses production objects and the common test harness. CCD,
MDF, NRG, DAA, GBI, UIF, B5I, BWI, CDI and PDI fixtures are generated at runtime. No external image
files or root privileges are required.

CCD and MDF backend tests verify output bytes and progress counters at 63, 64
and 65 sectors, spanning the first batch boundary. CCD tests also check end
markers, invalid modes and incomplete trailing sectors at these boundaries.
The shared decoder tests run inside `make test-converters`. They exercise raw
DEFLATE and zlib framing, distance-one and overlapping/non-overlapping match
expansion with output-capacity guards, LZMA truncation, overlapping matches and decoder reuse
across different position and literal contexts, x86 BCJ filter
overlaps, and legacy sector descriptor and transfer errors. The compressed
vectors are embedded, so no external codecs or image files are required.

The integration suite injects CCD read errors before and after a complete
end marker and checks output bytes and progress during recovery.
MDF fixtures check all three original
sector signatures, short, exact and multi-batch extraction, incomplete trailing
sectors, rejection of unknown layouts and the full ISO signature. The real CLI
also checks all three MDF layouts at 20, 127, 128, 129 and 259 sectors, including
binary payloads and an incomplete trailing sector, with byte-for-byte output
and database registration assertions. Concurrent CLI registration checks cover
both an existing database directory and fresh directory initialization, including
byte-exact outputs and absence of lost or duplicate entries. Run `make test-converters STATIC=1` on
the release toolchain to catch static/LTO-specific code-generation regressions
that may not occur in the separate converter test executable.
NRG fixtures cover NERO and NER5 footers, DAOI/DAOX and ETNF/ETN2 track
metadata, legacy TINF records, cooked Mode 2 data, variable track offsets,
footerless legacy ISO detection and offsets beyond 4 GiB using sparse files.
They verify exact payload extraction, including exclusion of a 156-byte
metadata trailer and padding before metadata, size estimates, progress counters,
pre-cancellation and rejection of malformed metadata and audio tracks.
UIF fixtures cover stored and zero-filled blocks, zlib-framed DEFLATE and
LZMA (including an independently encoded x86 BCJ-filtered stream), compressed
and raw indexes, partial final sectors, version-dependent decoder selection,
reserved encryption-field values, encrypted and non-ISO image rejection,
sparse sectors, overlapping and unordered writes, backward input and output
seeks, a zero-filled block larger
than 64 MiB, size estimates, progress counters, malformed data, pre-cancellation
and recursive CLI discovery. Consecutive LZMA blocks check that decoder reuse
preserves independent stream state. A 16 KiB block of `0xff` bytes exercises
multiple Adler-32 reductions. Corrupting the checksum must cause conversion
to fail and remove the partial output. Synthetic tests do not establish full
real-image compatibility.
B5I/BWI, CDI and PDI tests compare exact output and progress for all ten
layouts at 63, 64, 65 and 129 sectors. Raw layouts also test sync and mode
failures around batch boundaries, valid-prefix counters and partial-file cleanup.
The CLI suite compares 129-sector raw images for all four extensions against
expected ISO payloads to catch differences in the linked executable.
BlindWrite and DiscJuggler fixtures cover eight cooked/raw layouts, ISO
volume descriptor validation, upstream pregap rules, CDI footer versions,
trailer exclusion (including unknown CDI footers), known-track padding,
truncated declared volumes, boot descriptors, rejection of unsupported multiple-track layouts and sector modes,
size estimation, progress, pre-cancellation and recursive CLI discovery.
A synthetic CDI v3.5 two-session audio/data fixture checks 2,336-byte Mode 2
Form 1 extraction, absolute LBA preservation, relocated descriptors, exact output,
size estimation, progress, pre-cancellation and retry, malformed metadata,
Form 2 rejection inside the volume and exclusion of trailing Form 2 padding.
PDI fixtures cover the original 304-byte header, cooked and Mode 1 raw
sector layouts, byte-exact output, size estimates, progress counters,
pre-cancellation, missing headers, truncated declared volumes, RAW16 rejection
and CLI discovery.
DAA/GBI v1.10 fixtures verify byte-exact raw chunks, repeated buffer swaps,
transitions between raw and compressed chunks, and padded final chunks.
Compressed index fixtures exercise little-endian sizes below and above 255 bytes.
Malformed DAA fixtures exercise
index-buffer cleanup after setup and decompression failures and missing volumes. The target accepts the same build
options as the unit suite, including `SANITIZE=1`, `SANITIZE=2`, `SANITIZE=3`, `FAST=1` and
`STATIC=1`.

The NRG suite rejects maximum-width track offsets, lengths and footer offsets.
The output failure fixture sets a 1 KiB file-size limit in a child for each
format. It requires an actual SIGXFSZ, one failed conversion, no import and
removal of the partial output.

`cancellation.cpp` cancels every converter twice at its first progress report. The
progress counter sits on a read-only page, so the first update faults, the handler
requests cancellation and the update is retried. Each case checks partial-output
removal, an unchanged source and a complete retry. If the handler cannot restore
write access, it exits the test binary to prevent an endless fault loop.

### Native line editor

The standalone PTY regression test compiles the native editor, its fixture
driver and their required modules (`std`, `isocmd.backend.platform.posix` and
`isocmd.frontend.util.editor.lineEditor`), without other application modules or third-party
input libraries. It requires GCC 15 or newer:

```sh
sh tests/nativeEditor/run.sh
CXXFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" sh tests/nativeEditor/run.sh
```

This test is also run by `make test-integration`. It covers UTF-8 editing,
Ctrl+g midpoint jumps on even, odd, mixed UTF-8, single-character and empty lines,
Ctrl+u and Ctrl+k at the beginning, middle and end of the line, forward deletion,
multiline bracketed paste, UTF-8 backward and forward deletion, screen clearing
without losing input, history navigation, unbound editing shortcuts,
startup/idle/custom-input hooks, byte-key rebinding, CSI/SS3 aliases, hotkeys,
filesystem and callback completion, sorted/deduplicated candidates, empty
submission versus EOF, interleaved cursor-position reports and typeahead,
and exact terminal
attribute restoration, including exception unwinding. The full application
PTY suite remains necessary to verify the existing prompt controllers and
rendering together with the native editor.

### Resize channel regressions

The unprivileged integration suite directly exercises all six resize channel
owners, including persistent descriptor reuse, transient descriptor retirement,
blocking writer reads, non-resize wake bytes, repeated stop, duplicate progress
start, nested signal-handler chaining, restoration of ordinary and SA_SIGINFO
handlers, default and ignored dispositions, and pending notification retention
when the nonblocking pipe is saturated. The PTY guard tests additionally check
editor buffer range clamping, invalid insertion arguments, cursor clamping after
replacement, no-op history navigation and calls outside an active session.

### RAII and native editor restoration regressions

`make test-unit` checks the shared prompt-row rewind escape sequence, nested `AtomicFlagGuard` instances, `release()`,
normal and exceptional scope exit, unmount-sensitive ISO-list restoration,
and cleanup of filtering indicators, staged paths, pending input and
completion mode. The terminal filesystem workflow also checks that filtering
remains locked until the synchronization banner disappears. `make test-integration` runs an isolated PTY child that
checks exact native-editor handler pointers across selection, search, copy/move,
remove, live preview, settings (including enum and numeric completion), USB
mapping and confirmation modes. It checks startup, completion display,
attempted-completion, redisplay and event hooks, including scope unwinding.

The PTY tests compare terminal flags, control characters, speeds, SIGINT and
SIGWINCH dispositions (including masks and flags), and the process signal
mask after Esc, Ctrl+d, a resize followed by cancellation, and a throwing
pause repaint callback. A directed SIGWINCH on a worker thread immediately
before the pause wait must also repaint without keyboard input. Tests
distinguish restoration of previous state from resetting to application defaults. In particular, the USB mapping guard's
intentional SIGINT-ignore and disabled-VEOF policy is asserted, not changed.
No external dependencies or production code changes are required.

### Shared batch execution and result counters

The unit thread-pool suite (`tests/unit/threadPool.cpp`) also exercises
`WorkerGroup<void>` and `OperationBatchResults`. A two-worker pool runs four tasks
that increment the successful, failed, skipped and cancelled counters separately.
The worker group leaves scope without an explicit wait; the test then takes a
final snapshot and checks that each outcome count is exactly one. This covers
scope-bound waiting and final outcome accounting together. It does not establish
exhaustive cancellation, exception or concurrency behavior for every controller.

The result-returning group test checks that a failure in the middle of
a batch propagates after scope cleanup and that a later job has finished.
The queue stress test also runs two pools concurrently and recreates one.
Live-resize regressions cover idle and busy shrink, growth, simultaneous
submissions, exactly-once execution and the configuration update/reset path.
The busy shrink test checks that cleanup skips busy workers, collects each
retired handle once and allows the pool to grow again. A start latch races
growth or shrink with shutdown while a running task throws. Its future must
preserve the task exception and later resize attempts must be rejected.
The USB UI fixture checks silent argument order and verification with a
fake writer. Configuration tests cover duplicate keys and comment retention.

### Shared progress-bar cancellation regression coverage

An isolated PTY fixture sends Ctrl+c during task-only and byte-tracked
operations, changes worker counters during cancellation cleanup, and checks
that interrupted and resized reports preserve the last visible percentage and
bytes while displaying the actual final successful-task count. It also covers
late successes when cancellation precedes the first frame and normal completion.
Additional frames enforce a 99% cap while tasks remain unfinished even when all
bytes have been processed, check actual bytes and average speed for failed
and partial batches, and verify a 713,400-task zero-byte batch with stdin
redirected to EOF does not produce NaN or excessive repaints.
The fixture does not mount devices or modify files.

### Asynchronous USB cancellation regression coverage

The unit and integration suites check that cancellation remains latched after
resetting the global UI flag, including direct and buffered Windows copy paths,
CRC-64 readback, and the lifetime of moved progress records. The PTY test holds
an injected writer in flight while the UI returns, checks that its device stays
reserved, edits the buffered-write setting, then releases the writer and checks
that cancellation and its original settings snapshot are preserved. The
privileged loop-device suite also checks the raw writer after a short write with
latched cancellation and a reset UI flag. No additional dependencies are needed.

Unprivileged unit tests use synthetic sysfs and mount-table fixtures to exercise
the production busy check, device validation in both modes, and status labels.
They cover pending writes, read-only I/O, missing or malformed counters, mounted
status priority, drain reservations and acceptance after the device becomes idle.
No actual block device is opened or modified.

### Privileged tests (optional)

```sh
make test-privileged
```

Run this command **without sudo**. The target builds the application, privileged
tests, integration tests and private menu executable as your ordinary user.
It invokes `sudo` separately for the ownership checks and the loop-device runner.
Test targets reject root invocations before generating any build or cache files. The application and helper scripts are staged in a root-owned temporary directory. The runner's temporary root-owned files are cleaned up
on exit; it does not write to the project's build tree or standard-library cache.

To rerun both stages of an already-built release manually:

```sh
sudo sh tests/privileged/ownership.sh build/release/tests/isocmd-integration-tests build/release/tests/isocmd-menu-test
sudo sh tests/privileged/run.sh build/release/tests/isocmd-privileged-tests ./isocmd build/release/tests/isocmd-cli-tests
```

If an older Makefile was run under sudo, restore ownership of existing generated
files before compiling or cleaning again. From the project directory, for each
of the following directories that exists:

```sh
sudo chown -hR --from=0 "$(id -u):$(id -g)" -- .std-cache
sudo chown -hR --from=0 "$(id -u):$(id -g)" -- build
```

For a custom `BUILD_DIR`, use that generated directory instead of `build`.
The ownership repair affects only root-owned entries in the specified trees.

The privileged suite requires Linux, util-linux (`losetup`, `unshare`, `mount`, `umount`, `script`),
coreutils, findutils, `sudo` for automatic elevation, two available loop devices,
a filesystem supporting loop-device direct I/O, at least two writer threads,
and root privileges with CAP_SYS_ADMIN and CAP_MKNOD. The runner creates a
fresh 16 MiB sparse backing file in a root-owned private temporary directory
and attaches a new loop device. No user-supplied device path is accepted by the
runner. The executable independently verifies that the block device is a whole
loop device and that its kernel-reported backing inode/device and size match
that fresh file before calling the real raw ISO writer. It checks the written
bytes, alignment padding, completion flag and untouched trailing byte.

The end-to-end `w2usb` CLI suite creates a second 16 MiB backing file and
runs 26 independent scenarios against the two disposable loops. A private
mount namespace replaces `/dev` with a fresh tmpfs (only two verified block
nodes, `/dev/sdzzy` and `/dev/sdzzz`, plus minimal character devices and a
private devpts instance). A synthetic `/sys/block` supplies removable USB
metadata, capacity and in-flight counters. Both aliases are independently
checked with `LOOP_GET_STATUS64` against their root-owned backing files;
original loop descriptors stay open throughout the suite. No production
validation bypass or production source modification is needed. Before each
case the two verified loops are reset; full-device byte comparisons verify
successful writes, positional mapping, zeroed tails and no changes on
validation failure. Verbose cases use a 120x24 PTY with separate application
stderr; silent cases require empty raw stdout and stderr on dispatched jobs.
The 12 verified scenarios cover single, broadcast and paired writes, invalid
images and mixed success/failure batches in both modes, plus a multi-chunk
image with a partial final sector (nonzero padding sentinel and untouched
tail marker). With `--verify`, successful verbose rows show PASS after
successful readback or N/A when the CPU lacks checksum support. N/A rows
count toward Written only. All cases check exact exit status and the full
contents of both devices. Verbose verified runs assert separate Written and Verified
counts, and ordinary writes must omit Verified. Checksum mismatch and readback
cancellation are injected in the separate privileged writer executable, which
asserts that a flushed write remains successful even if readback fails or is
cancelled. The PTY tests also check mixed verification results and cancellation
with distinct write/verification counts, including after a resize.
Mounted rejection uses a private tmpfs mount with the test device name as
its source, rather than mounting or formatting the loop. Busy rejection
uses a synthetic in-flight counter. Each case runs in its own shell so
regressions do not prevent later cases from executing. All-success verbose
cases require exit 0, guarding against the previous mismatch between UI and
CLI progress vectors.

### Mount detection

`detection.cpp` passes generated ISO 9660, UDF, HFS, HFS+, APM and GPT images to
`mountIsoFiles()` and records the libmount filesystem type, offset and size limit.
The mount call is intercepted, so no filesystem driver or formatting tool is used.
It checks the requests, not that a kernel can mount the resulting volumes.

### Windows `w2usb` CLI

`windowsWriteCli.sh` runs the application against disposable loop devices: FAT-only
and FAT32 + NTFS writes, `--silent`, `--verify`, a mixed success/failure batch and a
16 MiB target preformatted as FAT16. A 17 MiB ISO must fail validation and
leave the entire target unchanged. A smaller installation ISO passes the byte
comparison but cannot create its 1 GiB boot partition. The suite checks that
the signature wipe occurred and the job reports failure in silent and verbose
modes. Successful cases check summary counters and file placement.
It needs the same tools as the Windows writer tests below, including `mkfs.ntfs`.

### Windows end-to-end verification

With `xorriso` or `genisoimage`, `parted`, and `mkfs.fat` (dosfstools),
the privileged runner generates a synthetic Windows PE-style ISO and tests the
real FAT-only writer. With `mkfs.ntfs` (ntfs-3g) it also tests the FAT32 + NTFS
installation layout. The kernel must support ISO9660, VFAT, loop partition
scanning and (for the full layout) the production writer's writable NTFS driver
(e.g. ntfs3). Missing ISO/format tools produce explicit SKIP messages;
a write, mount or verification failure with the tools present fails the suite.
Allow two additional available loop devices (one writable target and one
read-only source ISO loop) and sufficient free disk space for the filesystems.
Each layout is tested with `buffered_writes=off` (direct I/O) and
`buffered_writes=on` (buffered I/O). Each of the four cases uses a fresh sparse
1280 MiB backing file, needed for the 1 GiB ESP plus NTFS data partition.
Fixtures are not bootable Windows images.

The actual `writeIsoToDevice` dispatcher runs with `verifyRequested=true` in a
private mount namespace. A root-owned alias directory links only to the pinned,
independently checked disposable target and its kernel-created partition names;
normal host `/dev` remains visible for libmount's read-only ISO loop allocation.
No external target path is accepted by the runner. The test checks GPT, exact
partition count, filesystem types and labels, per-partition file routing,
empty files/directories, distinct multi-chunk payloads, exact written/verified
byte counts, completion state, and absence of leaked mounts. It independently
remounts the resulting filesystems read-only and compares fixture file bytes,
without using the production checksum algorithm. All four cases run separately
with mode-specific PASS/FAIL messages; a failed case propagates a nonzero exit
status. These fixtures do not establish bootability.

The buffered dual-partition case injects failures starting `parted`, `mkfs.fat`
and `mkfs.ntfs`, NTFS mount failure after FAT succeeds, partial NTFS writes
followed by ENOSPC, a final FAT sync error and failed normal and lazy libmount
cleanup. It also cancels during copying and readback and corrupts a verification
read. Each case checks that the injection took effect, the write and verification
flags agree with the failure stage, and mounts and temporary directories are
released. A final clean write verifies recovery on the same loop. A mounted
partition must prevent a new write.

The raw loop test removes a private alias, supplies a stale disk generation, and runs a competing writer in a child process while the parent holds
the writer lock. It checks the device prefix and then writes with a fresh
snapshot. The generation case skips when the kernel lacks disk sequence support.

### ISO mounting

If `xorriso` or `genisoimage` is installed, the runner also generates an ISO and
calls the production mount/unmount functions in a separate private mount
namespace, with a private empty directory bind-mounted over `/mnt`. It verifies
the mounted file contents and removal of the mount point. Three private empty
tmpfs mounts exercise EBUSY and EINTR during lazy detach, mixed batch counts,
per-target records and a successful retry. It also invokes the real CLI in the same namespace and checks mount/unmount success, failure, skip, mixed results, summaries and silent mode. If neither ISO creation
tool is available, this part is explicitly skipped. No physical USB writes or
host mount/unmount targets are used. Loop detach and temporary-file cleanup are
attempted on exit; if detach fails, the backing directory is retained and its
location printed. A forced kill, power loss or kernel failure can prevent cleanup.
Run only in a trusted environment, not alongside other privileged loop-device
management processes.

## Layout

```text
tests/
├── cli/
│   ├── runner.h            # shared command results and fixture helpers
│   ├── main.cpp            # process capture, timeouts and diagnostics
│   ├── arguments.cpp       # CLI parser and permission checks
│   ├── import.cpp          # import diagnostics, scans and persistence
│   ├── convert.cpp         # dispatch, output bytes and database registration
│   ├── diagnostics.cpp     # shared result checks and failure-report self-tests
│   ├── privileged.cpp      # root validation and isolated mount/unmount cases
│   └── write.cpp           # USB status, output and read-only device comparisons
├── common/
│   ├── testHarness.h       # release-active checks, fixtures, group runner
│   ├── comparison.h        # CHECK_EQ and value, byte and vector comparisons
│   ├── failureReport.h     # shared failure layout and source locations
│   ├── sandbox.sh          # private HOME, XDG, TMPDIR and cleanup
│   ├── ioFaults.h          # scoped inode-specific fault scripts
│   ├── monitorIo.h         # integration-only monitor I/O declarations
│   ├── ioFaults.cpp        # test-only linker wrappers
│   ├── terminalDiagnostics.h  # PTY failure reports and raw capture logs
│   ├── terminalSync.h     # PTY synchronization markers and session hooks
│   └── terminalSync.cpp   # test-only marker implementation
├── unit/
│   ├── filtering.cpp
│   ├── selection.cpp
│   ├── sorting.cpp
│   ├── configuration.cpp
│   ├── rendering.cpp
│   ├── fileOwnership.cpp
│   ├── searchBackends.cpp
│   ├── verboseResults.cpp
│   ├── database.cpp
│   ├── threadPool.cpp     # worker pool, batch lifetime and result counters
│   ├── deviceDiscovery.cpp
│   ├── deviceMonitor.cpp   # uevent filtering and refresh deadlines
│   ├── history.cpp
│   ├── writeTelemetry.cpp
│   ├── usbBusy.cpp
│   ├── scopeGuards.cpp
│   └── usbUtilities.cpp
├── converters/
│   ├── main.cpp           # standalone converter test registry
│   ├── converters.cpp     # shared batch and size estimation tests
│   ├── cancellation.cpp
│   ├── decoding.cpp       # shared decoder boundaries and failure paths
│   ├── fixtures.h         # shared fixture helpers
│   ├── legacy.cpp
│   ├── mdf.cpp
│   ├── nrg.cpp
│   ├── uif.cpp
│   ├── daa.cpp
│   └── run.sh             # isolated converter test runner
├── integration/
│   ├── main.cpp
│   ├── persistence.cpp
│   ├── transferFaults.cpp
│   ├── filesystem.cpp
│   ├── cancellation.cpp
│   ├── bgImport.cpp
│   ├── resizeChannel.cpp
│   ├── sharedProgress.cpp
│   ├── terminal.cpp
│   ├── terminalSession.h   # shared PTY controller and helpers
│   ├── terminalDriver.cpp  # editor and menu navigation
│   ├── terminalFilesystem.cpp
│   ├── terminalSettings.cpp
│   ├── terminalSearch.cpp
│   ├── terminalWrite.cpp
│   ├── terminalProgress.cpp
│   ├── editorGuards.cpp    # editor guard and restoration tests
│   ├── usbWriter.cpp
│   ├── ioRecovery.cpp       # Windows copy engine syscall faults
│   ├── deviceMonitor.cpp   # local datagrams and notification faults
│   ├── writeUi.cpp         # safe mapping, progress and injected writer child
│   └── run.sh
├── nativeEditor/
│   ├── driver.cpp         # standalone editor PTY regression tests
│   └── run.sh
├── privileged/
│   ├── detection.cpp
│   ├── targetRaces.cpp
│   ├── unmountFaults.cpp
│   ├── windowsFaults.cpp
│   ├── windowsWriteCli.sh
│   ├── mount.cpp
│   ├── usbWriter.cpp
│   ├── windowsWriter.cpp   # real Windows verification in both write modes
│   ├── ownership.sh        # isolated sudo ownership checks
│   ├── writeCli.sh         # isolated real w2usb CLI, PTY and data checks
│   └── run.sh
├── main.cpp                # unit test registry
├── run.sh                  # unit and CLI sandbox setup
└── README.md
```

## Coverage

| Suite | Coverage |
| --- | --- |
| Unit: filtering | Smart case, AND/OR, exclusions, escaped delimiters, subset order, caches, explicit path/basename/unmount projections, committed source indices and fixed-seed scalar oracle for SIMD filtering |
| Unit: selection | Shared strict index/range parser, malformed-versus-overflow precedence, caret suffixes, invalid staging tokens, duplicates, path stability across reordering and pruning |
| Unit: sorting | Natural ordering, path/name modes, parallel cache sorting during a filename-only toggle with the ordinary sort slot occupied, shared sort caps of 1 and 2, recovery after worker exceptions, cache mode mapping and distinct cache/mutex ownership, list views |
| Unit: configuration | Validators, defaults, self-repair, atomic replacement, read-only failures, on-disk order, automatic import and capacity migration, database capacity recovery, migration of former 11–64 MiB settings to the 10 MiB ceiling and pagination |
| Unit: rendering | Themes, fallback colors, ANSI/line-editor markers, shared UTF-8 and ANSI CSI width/clipping (including offsets, incomplete CSI and zero budgets), list-row ellipsis fitting, ISO extension and minimum stem preservation, actual list pagination, filtered pending-index rendering and bidirectional filename-only toggles for ISO and conversion lists |
| Unit: compact verbose results | Mount and unmount inline operation labels and status symbols, all mount filesystem types and error codes, batch-level mount context failure wording and deduplication, names-only/full-path views, ordering and duplicate suppression; structured transfer error tokens, operation labels, deferred full/short/filename-only source paths, concurrent publication, natural filename order, case and error ties, repaint stability, visible duplicate suppression and batch cleanup |
| Unit: pagination commands | PageUp/PageDown at boundaries, direct jumps, invalid/overflow jumps, shrinking and disabled pagination |
| Unit: write telemetry | Raw and Windows EMA, 1 s sample floor, exact 60/300 s stall thresholds, recovery, counter regression, 99% cap, shared decimal speed formatting and unit boundaries |
| Unit: USB mappings | Multiple targets per ISO, duplicate canonical paths, malformed and missing mappings, permissions, non-USB rejection and capacity checks |
| Dedicated converters | Byte-exact CCD, MDF, NRG, DAA, GBI, UIF, B5I, BWI, CDI and PDI output, sector layouts, DAA chunk types, counters and pre-cancellation |
| Unit: database | Persistence, merge counts, unreadable snapshots, overlapping concurrent writers, stale-entry and symbolic file link removal, linked parent directories and inaccessible-path retention, configurable byte limit including the exact 10 MiB ceiling, deferred shrinking and oldest-entry eviction |
| Unit: symlink policy | ISO and image file-link exclusion, broken and circular links, implicit directory-link exclusion and explicit directory-alias traversal; database tests also cover replacement of an indexed ISO with a symlink |
| Unit: search backends | All eight image cache kinds, case-insensitive extensions, nested and repeated paths (including interleaved siblings and similarly named directories), cache deduplication including preexisting discovery entries, progress cadence, raw filesystem error and cancellation notifications, cancellation during traversal and at final progress with existing cache preservation and successful retry across all eight cache kinds, headless ISO traversal, single ISO/image visits with errors before or after explicit descendants |
| Unit: thread pool | Exactly-once execution, 1–16 workers, concurrent producers, move-only values, inline/heap callable lifetime and ownership, throwing-move fallback, futures, exceptions, nested tasks, live resizing and shutdown; shared batch scope-exit waiting and successful/failed/skipped/cancelled snapshot counts |
| Unit: USB utilities | ISO 9660/UDF and Windows signature detection (including the 8 MiB scan boundary), CRC-64 reference vector and readback, latched cancellation, progress moves and aligned buffers |
| Unit: USB busy | Synthetic in-flight counters, mounted/busy status priority, shared mount snapshot consistency, fresh validation and drain reservations |
| Unit: scope guards | Atomic flag restoration, nesting and release; selection cleanup and unmount-sensitive list restoration |
| Unit: USB monitor | USB block uevent filtering, malformed and truncated fields, synthetic timestamps for status updates, fallback discovery and missed-event recovery |
| Unit: device discovery | Synthetic sysfs/dev/proc fixtures, USB ancestry, removable flag, ignored device names, symlink aliases (including unexpected enumeration aliases), malformed removable attributes, whitespace-delimited mount sources, model and partition mount detection, same-path disk generation changes and missing/malformed `diskseq` fallback |
| Unit: history | Independent folder and filter histories, newest-entry deduplication, limits, disabled history, missing/empty files |
| CLI | Version/parser errors on stderr; conversion discovery, depth, deduplication, symlink exclusion, success, existing output skip and database registration (including silent and mixed batches), backend failure and cleanup, mixed validation/backend batches, final progress status, per-file messages and summary counters; raw silent output including explicit image-link rejection; preservation of conversion destination symlinks and their targets; exact ISO bytes; unprivileged permission errors for mount/unmount/write even in silent mode |
| Integration: filesystem | Actual copy/move/delete, copy and failed publication near the Linux path length limit, rejection of stale symlink selections during copy, move and delete, source aliases in overwrite and mixed-destination moves, symlink replacement, independent hardlink copies, copy under a shared directory lock, preservation of unmarked v2 and v3 filenames, preservation of existing `.part` files and symlinks during copy, overwrite, failed publication and move fallback, counters, callbacks, missing source, failed rename cleanup, scan depth and directory symlinks; database eligibility for existing regular destinations, mixed batches, semicolon filenames, cancellation and non-regular conflicts |
| Integration: cancellation | Real SIGINT handler, pre-cancelled copy/move/delete/scan, active FIFO-fed copy cancellation, active partial protection, real SIGKILL after one chunk, one scan per directory per batch across aliases, marked recovery in the next batch or unmarked preservation without filesystem support, preservation of existing partial files and cleanup of temporary output and recovery |
| Integration: USB writer | Invalid ISO, rejection of regular-file target, Windows copy engine (file bytes, directories, empty files, early EOF, missing file, cancellation) |
| Integration: I/O recovery | Windows copy engine: EINTR, short reads and positional writes, premature EOF, EIO, ENOSPC, zero writes, aligned/unaligned direct-write recovery, unsupported preallocation, active cancellation, exact partial-byte counters, truncation and clean retry (regular files); transient and permanent cleanup truncation faults, close EINTR/EIO after failed copies, FAT32 and NTFS O_DIRECT flags, configured FAT and NTFS chunk sizes, byte-exact direct tail zeroing and untouched buffered tails, exact CRC/progress, restart exhaustion and tail truncation failure; deterministic double-buffered read/write overlap in both write modes on both filesystem paths, worker cleanup and retry; buffered mode flags, unaligned short writes, exact CRC/progress, ENOSPC, cancellation and empty files |
| Integration: background import | History parsing, shared ISO search-root normalization (dot components, repeated separators, parent paths and symlink semantics), nested discovery, explicit aliases, duplicate suppression, completion and worker accounting, stopped import, restart and missing history. The three-component grouping, shallow ancestor recovery and grouped alias tests run only when the sandbox path has exactly two components (e.g. `/tmp/isocmd-tests.XXXXXX`) to keep scans inside the sandbox. |
| Native editor: PTY | Malformed CSI and SS3 input followed by Enter, cursor movement or UTF-8, UTF-8 editing, Ctrl+g/Ctrl+u/Ctrl+k, ignored shortcuts, paste, history, completion, keybindings, hooks, cursor reports, EOF and terminal restoration in C and C.UTF-8 locales |
| Integration: editor guards | Exact handler and hook restoration, scope unwinding, signal and terminal state, settings and USB mapping guard policies |
| Integration: live search progress | Shared production renderer with ISO and image prompts, stable count during width and height changes, clipping down to one column, synchronized full repaint, final counts and SIGWINCH restoration |
| Integration: PTY | Terminal resizes and a rapid resize burst during typed input, independent resize/background hooks, repaint, input preservation, input styling with a clipped prompt label and line-editor/signal state restoration |
| Integration: menus | Real application main menu, invalid choice, resize with typed input, ManageISO, Convert2ISO and image search, ImportISO, Settings, Esc/EOF return and normal exit |
| Integration: interactive workflows | Real PageUp/PageDown and page jumps, refresh completion during selection Help, simultaneous import and pruning under a committed filter, clearing a typed index when refresh shifts rows, empty refresh returning to ManageISO with partial input, live filter scroll, query replacement, resize, no-match retry, cancellation, staged copy, rejected/confirmed delete and move with filesystem checks; database registration after all-conflict copy/move batches without overwriting existing files; byte-exact shared folder history preservation across copy/move and recalled-entry edits; compact status-symbol copy, delete and move reports, resize repaint, Enter/Esc/Ctrl+d dismissal and no stale report text |
| Integration: interactive settings | Real settings editor category navigation, local indices, help, multi-setting PageUp/PageDown and direct jump, folder and filter labels, database capacity validation, typed input through resize, persisted update across process restart, effective thread pool size before and after live resizing and after restart and reset, skip, Escape and declined/confirmed reset |
| Integration: interactive appearance | Switch original → dracula → ocean through Settings, change base and skin, assert raw ANSI palette on menu borders, prompts, settings headers and ISO rows, row reset and width after resize, restart persistence and restoration of defaults |
| Integration: interactive import | Invalid and mixed directory input, overlapping directory scans, one native diagnostic per failed root, exact database contents, repeat import, report resize, statistics, independent history clearing and database clearing without deleting source files |
| Integration: interactive conversion | BIN/IMG discovery and empty cache, shared folder history persistence for valid conversion search paths, retention of existing import paths and exclusion of invalid paths, staged selection clearing, filtering, executing a staged source index from a different filtered view, exact ISO bytes, invalid-sector failure and cleanup, existing output preservation, database registration of new and skipped regular ISO outputs, shared statistics and filter history clearing from image search, cache listing and clearing; accept/decline verbose results, assert compact success/failure/skip symbols and original diagnostic codes and dismiss with Enter/Esc/Ctrl+d |
| Integration: USB monitor | Subscription failures, descriptor cleanup, sender checks, bounded event draining, oversized datagrams, mount readiness and recovery from interrupted or failed I/O |
| Integration: USB UI | Injected discovery/validation using harmless device names; empty device list message, live insertion/removal and busy-state transitions with retained text and cursor position, rejection of excess targets for one ISO and retry at the worker limit, reordered snapshots, batch rejection and fresh selection after a target disappears at confirmation, invalid mapping retry, confirmation resize, decline and prefill, multi-device task ordering, completed/partial/failed summaries |
| Integration: progress | Real WriteScreen rendering at 10/50/99/100%, kB/s, MB/s and GB/s speed alignment, bar glyphs, filename clipping, active/result resize, DONE/PASS/N/A/FAIL/CXL, verification bars and interrupted summary; copy result resize at verbose prompt, shared 99% cap before completion, actual failed/partial byte reporting, redirected stdin repaint bounds, large zero-byte batch and shared zero-speed formatting and binary database capacity labels |
| Privileged | Raw writer on verified disposable loop device; 19 raw I/O scenarios (EINTR, short reads, aligned and unaligned short writes with bounded restart, premature EOF, EIO, ENOSPC, zero writes, final fsync EINTR retries and hard failure, close EIO during failure cleanup, active cancellation, clean retry and source growth with and without verification), actual source and target FD_CLOEXEC flags, exact device prefix/padding and untouched tail; CLI USB argument and device validation (including multiple errors and duplicate targets); 26 real raw-writer CLI cases (14 ordinary and 12 with `--verify`): single/broadcast/paired success, invalid image, mixed batch, capacity/duplicate/mounted/busy rejection, verbose per-job status and summary, silent output, exit codes and full-device data checks; optional full Windows FAT-only and FAT32 + NTFS verified writes in direct and buffered modes on disposable partitioned loops, competing exclusive claim rejection before successful retry, unchanged initial disk prefix, independent read-only remount and byte comparisons; optional private-namespace ISO mount/read/unmount and CLI success, skip, failure, mixed results, status/summary and silent mode; empty mount-parent cleanup and preservation of nonempty parents through CLI batch dispatch |

`transferFaults.cpp` injects `write()` and `close()` failures into copy, overwrite,
multi-destination move and (when `/dev/shm` is a separate filesystem) cross-device
move destinations. Position-dependent bytes expose incorrect offsets when
a short write resumes. After a partial write, the fixture grows, shrinks,
replaces or rewrites the source, or creates a competing destination. It checks
source preservation, destination bytes, temporary-file cleanup, counters,
import eligibility and retry for copies and cross-device moves. A separate
same-device test creates a conflict just before the final rename.

### Interactive elevation coverage

The unit suite checks the selection protocol with literal filenames, malformed
settings, truncated data, a large batch and invalid operation or path combinations.
The CLI suite checks rejection of direct unprivileged helper invocation. Neither
test starts sudo. The unit test also checks that a development build selects
the numeric parent process executable link. Testing the authentication prompt, PTY
handoff and successful privileged operations requires a separate disposable
system with sudo. Test both a local build and a root-owned installation.
Check the following messages after the operation name. The unit suite
checks the Linux wait status mapping without running sudo.

| Condition | Message |
|---|---|
| SIGINT terminates the process the parent waits for | `privilege elevation cancelled` |
| Exit 1 or 130 with the parent cancellation flag set | `privilege elevation cancelled` |
| Exit 1 or 130 without parent cancellation, launch failure or unexpected exit | `privileged operation failed` |
| Missing or non-executable sudo | `sudo unavailable` |
| Cannot resolve the running executable | `cannot resolve /proc/self/exe` |

If sudo handles Ctrl+C and returns 1 or 130, check whether the parent also
received SIGINT. The numeric exit code alone cannot confirm cancellation.
After cancelling, start another batch and check that the previous interrupt
does not affect the new result. Success and unchanged unmounts stay silent.

Check denied authentication and Ctrl+C first. When a password is required,
check the operation label, count and local path (including any literal percent
signs). On a retry, check that only one notice and password field are visible,
the cursor returns to the password field, and sudo's diagnostic remains below
it in the failure color. With a local build, narrow the terminal from 100
to 38 columns before a retry so the path wraps, then widen it again.
Also resize after Enter, while authentication is pending. Start in a tall
window, shrink to five rows during the delay, then expand on the next retry.
Check that a single prompt remains, without fragments of the old header in
scrollback. A retry diagnostic may be overwritten if it no longer fits.
With an unwrapped
local build path, start at 80 columns by 5 rows to check compact spacing.
In a taller window, check for a blank line before the password field.
Allow one extra row for each wrapped line. Check that the header
appears once and the retry message stays below the field when space permits. Verify that selection
errors remain above the prompt. Live reflow depends on the terminal.
At the return prompt following a failed operation, resize twice. The original
diagnostics and failure should remain available, with one return prompt and
no screen clear. The editor guard PTY test covers this pause without sudo.
With cached authorization, verify that neither the local build line
nor the root access notice flashes before progress or USB mapping. Verify that the parent returns to the same user's list. Test
mount and unmount only with disposable fixtures and leave USB mapping with Esc
before confirming anything. Never use a physical USB device for tests.

## Safety and limitations

Each ordinary runner starts a new process with isolated HOME, XDG directories,
TMPDIR, and current directory, and uses timeouts to make hangs fail. Unit and
integration fixtures are temporary regular files, directories and a FIFO. USB discovery
uses explicit synthetic roots; normal production entry points still use the system roots.
The unprivileged CLI tests exercise conversion in the sandbox, and only dispatch mount, unmount
and USB commands when running unprivileged to check permission rejection. No real
mount or USB write is attempted by those tests. CLI assertions capture stdout and stderr
separately, remove ANSI CSI sequences and line-editor nonprinting delimiters for text comparisons, check raw silence, and verify
exit codes and filesystem effects. They do not depend on timing, theme colors or progress
speed. Skips count as successful jobs, and validation errors affect the exit code but
are not counted as dispatched-job failures. The privileged CLI USB validation-only tests use missing arguments or `/dev/null`,
guarded as a character device without a sysfs block entry. End-to-end CLI writes
target only verified disposable loop devices. The raw writer tests expose
only the two target block devices in their private `/dev`. The Windows CLI
tests keep the host's `/dev` accessible through a bind mount inside the
private namespace. They link loop devices and partition nodes into the
private `/dev` for ISO loop allocation and access to the target partitions.

Real mount CLI tests run only inside the
private mount namespace with the sandbox bound over `/mnt`. The menu test uses a separately compiled app with
a private lock. The workflow test seeds an isolated database with temporary regular files and checks real copy, move and delete operations only on those fixtures. Run unprivileged.
The extended interactive settings, import and conversion cases each run in a fresh nested sandbox with an independent HOME, configuration, history, database and private menu lock. They launch the real menu binary and assert persisted configuration and exact file contents, not only rendered messages. No physical devices or privileged operations are used.
PTY workflows synchronize on test-only line-editor session and pause markers plus
completed input rows, rather than user-facing prompt wording or icons. The
menu-test and integration binaries use a separately compiled editor with a
test-only prompt-entry marker; the pause marker uses a linker wrapper.
Prompt rendering checks use the actual displayed label, input clipping and ANSI
colors; result/status and filesystem assertions remain independent of prompt copy.
The PTY checks also require live-preview and resize frames to commit only after
painting the input row, USB result resizes to commit with the pause prompt,
and running progress rows to overwrite before clearing
stale tails. Standalone editor tests count redraws for unchanged built-ins,
custom bindings, completion, clear-screen and same-length history changes.
The settings guard checks observe each actual line-editor session and assert its
keybindings and hooks directly.
The USB UI tests inject discovery, validation and a writer callback. Injected
discovery bypasses the kernel monitor and uses the 300 ms fallback. The unit
tests use synthetic messages and timestamps. Separate monitor integration
tests compile the monitor with test I/O functions scoped to the test thread.
They substitute a local
datagram socket pair for netlink and simulate readiness on the read-only
mount descriptor. These checks do not establish live netlink delivery,
mount notification timing or physical hotplug behavior.
An integration case feeds monitor results into the refresh scheduler across
notification loss, renewed delivery and a permanent receive failure. It checks
the transition to 300 ms polling without sleeps.
The fake writer never opens or writes any device. `/dev/null`, `/dev/zero` and
`/dev/full` are used only as existing canonical path fixtures for mapping and
read-only metadata checks. Telemetry tests inject timestamps, not wall-clock waits.
The database unit test also checks that failed sidecar lock acquisition leaves
imports, pruning and clearing unable to modify the database, and that writes
resume after the obstruction is removed.

Integration tests inject a short write followed by ENOSPC, file sync failure
and rename failure during configuration and database saves. They stop a child
just before database publication, kill or resume it, and compare the old open
reader with a fresh snapshot. A directory sync error after rename must report
failure even though the new snapshot is visible. This does not test power loss.

The database test additionally refuses to modify a database outside the runner's
sandbox or an already-existing database file. A failing group exits nonzero and
reports the failed assertion and source line.

The file I/O fault-injection wrappers are linked only into the integration and privileged
test executables. They match an explicitly registered file, directory or device identity or a scoped fixture directory and
are inactive outside a scoped scenario. Short transfers perform real reduced-size
I/O; injected failures return the requested errno without touching the target.
The raw writer uses the existing verified loop device, and the Windows copy
engine uses temporary regular files. No injection is compiled into or linked
with the normal application. Raw progress is sampled periodically; tests check its upper bound on failure
and exact unpadded byte count on successful completion. Unaligned direct-write results are simulated with one actual aligned sector
write followed by a one-byte rewind and a reported count of sector size minus
one; the final byte may already be on disk. Tests require a successful restart,
correct final bytes/padding, unchanged trailing data and a successful flush.
Injected close failures release the actual descriptor first, as on Linux.
Permanent truncate failure is expected to leave a partial file and a failed
operation; a fresh copy must replace it. Transient truncate and final fsync
EINTR must be retried, but permanent sync errors must not report completion.
The raw writer restarts an unaligned write chunk at most eight times and
counts replayed bytes only once. Tests also verify restart exhaustion, final
fsync EINTR retries, and Windows cleanup ftruncate EINTR retries. By default, Windows FAT32 and NTFS use buffered writes with rolling 4 MiB sync_file_range writeback pacing, writing exact logical bytes without direct-I/O padding, preallocation or chunk initialization. Optional direct mode uses aligned O_DIRECT payload writes with bounded chunk replay
and exact final truncation. NTFS retains best-effort preallocation; FAT32 initializes
one chunk at a time and drains any dirty final page after truncation.
In both modes, the final syncfs covers filesystem metadata and device-cache flushing before successful completion.

The unprivileged Windows copy-engine tests use regular files. The privileged
suite runs Windows CLI writes on disposable loop devices. Separate writer
tests inject a final FAT32 `syncfs()` failure, corrupt verification reads and
cancel copying and verification on the buffered FAT32 + NTFS layout.

Gaps include `rmdir()` failures, read-only remount failures during verification,
some converter edge cases, physical-device flashing, and exhaustive coverage
of interactive workflows and thread interleavings. The privileged raw writer fixture has a synthetic
ISO signature, not a bootable image. Passing sanitizers do not prove the absence
of all races or undefined behavior.

## Adding tests

Add a test function in the appropriate source file and register it in
`tests/main.cpp` or `tests/integration/main.cpp`. Use `CHECK(...)` from the
shared harness (unlike `assert`, it remains enabled in release builds).
Use `TempDir` and ordinary files for fixtures. Unit and integration `.cpp`
files are automatically discovered by the Makefile. Keep tests outside `src/`
and keep physical devices, real user data and system mount targets out of
all suites. Only the explicitly invoked privileged runner may create loop devices.

### Test-writing rules

- Add focused regressions using existing fault injection and registered runners.
  Assert actual converter and writer bytes and outcomes, and cover both direct
  and buffered modes for shared I/O changes.
- Keep CLI behavioral assertions in `tests/cli/` using the shared C++ runner.
  Exercise the real application executable and preserve checks of exit status,
  stdout, stderr and filesystem changes. Use `ExpectedText` where the format is
  defined and `CHECK_EQ(actual, expected)` for value comparisons.
- Avoid `std::regex` in `tests/cli/`: GCC 15 can fail to compile regex
  operations with `import std;`. Prefer direct string checks.
- Keep `tests/run.sh`, `tests/converters/run.sh` and their shared sandbox setup
  compatible with `/bin/sh`. The privileged Write2USB runner requires Bash.
- Keep shell scripts focused on sandbox setup, fixture generation, process
  orchestration, privileged device isolation and cleanup.
- Preserve source locations, production implementation hints and raw stdout and
  stderr in failure reports.

### USB checksum verification

The unit suite checks the CRC-64/ECMA-182 reference vector, an independent bitwise oracle across folding boundaries and all 16 alignment offsets, 4 MiB buffers, chunked updates, file sizes, corruption, cancellation and progress-state moves. Hardware checksum calculations require PCLMULQDQ and SSSE3. The unit suite also simulates unavailable CPU support and checks that completed writes retain their byte counts and successful completion state. The terminal integration suite simulates N/A after writing and checks the ordinary Written/Verified summary without an extra diagnostic. Integration tests exercise checksum capture in the Windows copy engine and the interactive USB flow with the persistent checksum setting enabled and disabled, without a second confirmation prompt. Settings tests cover migration, invalid values, persistence and reset. On CPUs without hardware checksum support, privileged tests check N/A, zero verified bytes and independent target contents. Only readback-specific fault injections are skipped. The privileged suite tests verified raw writes on its disposable loop fixture, including readback EINTR, short reads, corruption, EIO and cancellation. The real CLI suite also exercises `--verify` in verbose and silent modes (including multiple devices, partial batches, invalid images and sector padding). The optional privileged Windows tests now exercise the complete FAT-only and FAT32 + NTFS partition/format/copy/flush/unmount/read-only-remount/checksum workflow in both direct and buffered modes and independently compare the resulting file contents. The buffered full-layout case also covers checksum mismatch and cancellation.

The filter and search backend tests also cover committed-filter refresh and
source-index remapping (including short and long borrowed path keys), cache snapshot/erase isolation, shared pre-scan snapshots across directory workers
with concurrent live-cache changes, and sysfs device size
queries using synthetic roots. CLI conversion discovery and depth handling,
including symlink exclusion, are covered by `tests/cli/convert.cpp`. Conversion estimates are checked with explicit
single- and multi-format selections.

Shared size-formatting unit checks cover spaced byte and binary unit formatting from B through EiB, plus exact database byte counts below 1024 and rounded KiB above, both with spaced units. Interactive database statistics checks also cover the spaced capacity separator and units.

### File and directory ownership regression coverage

`make test-unit` checks invoking UID/GID resolution in separate processes,
including absent, valid, malformed, empty and overflowing sudo IDs.
`make test-integration` checks actual UID/GID of copied and moved files and
new nested destination directories, and verifies that existing directories,
copy sources and conflicting destination files retain ownership.
`make test-privileged` additionally runs the same interactive workflow in
private temporary fixtures with synthetic sudo IDs (12345:23456), both with
ordinary directories and a setgid parent (group 23457). It verifies inherited
directory groups and setgid bits. Copies receive the invoking UID/GID.
Same-filesystem renames preserve the source inode, owner and group.
No real user files or accounts are modified by these fixtures.

Conversion batch tests assert owned structured outcomes and deduplicated frontend messages across a full buffer and partial tail.

### Reading failure reports

C++ failures start with the test name and group available source locations
above the diagnostic. The `Assertion:` line identifies the failed check.
For CLI failures in a helper, follow
`CLI invocation:` to the case that launched the process. The `Implementation:`
line points to the command entry point. The underlying defect can also be in
a shared component. The report includes raw stdout and stderr.

Use `ExpectedText` where the expected output is built. The `Expected format:`
location can then point to a shared helper even when the assertion is in a
different file. Exact and prefix checks show the first differing byte
(zero-based) and escape whitespace. Import suffix checks compare the report
after the last scan announcement. Missing fragments show an excerpt near
the longest matching prefix. Record checks show the line matching the most
requested fields. These excerpts are hints.

All suites using `testHarness.h` can use `CHECK_EQ(actual, expected)` for
equality. It evaluates each operand once and reports the assertion location,
values, or the first different byte or vector index. Parenthesize the first
operand if it contains an unprotected comma. Use `CHECK(...)` for predicates
and short-circuit conditions. Neither macro can infer which code to edit.

For USB cases, `tests/privileged/writeCli.sh` runs each command after checking
the isolated devices. It passes the exit code, captured streams and two
read-only descriptors to the C++ checker. A byte mismatch identifies the
target, expected fixture and first differing offset.

The unit and converter launchers use `sh`. The privileged Write2USB launcher
requires Bash. The C++ diagnostic self-test runs under
`make test-unit` and checks source locations, command hints, normalization
and preservation of the raw output streams.

### Symlink policy coverage across suites

`make test-unit` covers discovery, database cleanup, and synthetic device aliases
(including relative by-id aliases, non-removable targets, partitions, broken links
and cycles). `make test-integration` covers stale source links in copy/move/delete,
copy/move destination links with and without overwrite, preservation of unrelated
link targets, and deterministic source replacement by a symlink during a short
write using the existing fault-injection hook (copy and cross-device move).
`make test-privileged` covers explicit mount source link rejection in both verbosity
modes, unmount through an alias to an allowed mount point, rejection of absolute
aliases outside the managed mount tree, and Write2USB source link rejection
(including broken links). Existing target snapshot tests exercise stale USB
identities and disappearing aliases on disposable loop devices. These tests
cover selected race windows, not every possible concurrent pathname mutation.
