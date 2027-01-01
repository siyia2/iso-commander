# AGENTS.md

ISO Commander (`isocmd`): feature-complete Linux C++23 CLI/TUI in maintenance mode.

## Scope

- Priorities: correctness, safety, reliability, compatibility, measured performance.
- Keep changes minimal and task-scoped. No unsolicited features, dependencies, refactors or abstractions. Preserve user-visible behavior unless asked.
- Without authorization, do not commit or change versions, packaging checksums or release metadata.
- Never edit root `README.md` or `src/frontend/tui/info/help.cpp` without explicit permission; report needed updates.

## Read first

Inspect relevant implementations and callers before editing. For focused tasks, search `ARCHITECTURE.md` headings and read the relevant sections or `###` subsections. Read more broadly for cross-subsystem changes or repository-wide reviews:

| Task touches | `ARCHITECTURE.md` section |
| --- | --- |
| Modules, layering | 2 |
| Startup, CLI/TUI dispatch | 3 |
| Results, verbose output, diagnostics | 3, "Results and diagnostics" |
| Search, database, lists, selection, filter | 4 |
| Mount, copy/move/remove | 5 |
| Conversion | 6; also 3 (`c2iso` flags) and 4, "Image discovery and cache" |
| USB | 7 |
| Threads, cancellation, lifetimes | 8 |
| Terminal, rendering | 9 |
| Build, tests | 10 |
| Settings, ownership, platform, instance lock | search for the module name |

Before running tests, read "Safety and limitations" in `tests/README.md`. Also, only when affected: `tests/README.md`, `README.md`, `man/isocmd.1`, `man/isocmd.conf.5` (public contracts). Editor, completion, history or prompt changes require `src/frontend/util/editor/README.md`.

## Code

- Interfaces in `modules/isocmd/`, implementations in `src/`; module names mirror paths; follow responsibility-based paths and naming.
- CLI/TUI orchestration goes in `frontend/cli/` and `frontend/tui/`, shared presentation in `frontend/util/`, execution subsystems in `backend/`.
- Layers: `backend/`, `frontend/{cli,tui,util}/`. `cli` and `tui` never import each other, `util` imports neither, `backend` imports no frontend. Application startup may import both frontends.
- Copy/move/remove, mount/unmount, conversion, USB validation and configuration persistence publish structured diagnostics; `frontend/util` owns their rendering, themes and source-path labels.
- Named modules, `import std;`, explicit acyclic imports, minimal exports from owning interfaces; no umbrella modules or compatibility re-exports. Implementation units declare their module after any global module fragment.
- Prefer `isocmd.backend.platform.posix` for POSIX APIs; localize specialized headers.
- Hybrid unity and `UNITY=0` builds must both work; no unity-only dependencies.
- Preserve state ownership, mutex and thread-affinity contracts (`ImageCacheStore`, `RefreshState`); avoid new mutable globals.
- Max 9 parameters and CCN 15 per function/constructor, tests included. Split or group cohesive inputs; no generic bundles or warning suppression.
- Prefer RAII, explicit ownership, narrow interfaces, allocation-efficient hot paths.
- Keep the native editor and converters: no Readline, no converter subprocesses.
- Preserve GPL-3.0-or-later and upstream copyright, license and public-domain notices.

## Formatting

- Compact 1TBS in all C/C++ including tests: attached braces (also lambdas, exports), `} else {`, `} catch (...) {`, braces on every control body. Standalone scopes open on their own line.
- Hard tabs; keep continuation alignment. No blank lines just inside blocks; blank lines between logical groups and adjacent definitions. Compact short inline definitions where readable.
- `lowerCamelCase` functions and methods unless an external API or C++ rule requires otherwise.
- In function bodies, only necessary `//` comments. Outside, Doxygen `/** ... */` (except namespace closers, license notices, tool directives).
- Namespace closers: `} // namespace name`, or `} // namespace` if anonymous.
- Preserve literals, directives and macro continuations; no unrelated reformatting.

## Invariants

### Operations and persistence

- Check both CLI and TUI callers of shared backends. Preserve CLI syntax, exit/error codes, `--silent`, `--verify`, verbose output and summaries.
- Distinguish success, failure, skip and cancellation; requesting cancellation does not mean cleanup finished.
- Preserve path-based selections through sort, filter and refresh, and staged target identity.
- Preserve DB locking, atomic replacement and batched imports, including partial batches. Import only successful outputs, plus existing regular ISO destinations from conversion skips or copy/move conflicts; never cancelled, failed or incomplete outputs.
- Interactive ImportISO and Convert2ISO save shared folder history. Copy/move prompts only recall it. Keep filter history separate. CLI commands never modify either history.
- A zero history limit disables prompt recall and saving while preserving the saved file. Automatic imports and manual refreshes can still read saved folders.
- Preserve destination creation, permissions, overwrite protection, conflict reporting and same-device moves. Use filesystem paths.

### Concurrency and terminal

- Preserve worker limits and scheduling. Declare `WorkerGroup<Result>` after objects it borrows; collect final counters after workers finish.
- Cancellation: ordinary operations use `GlobalState::g_operationCancelled` / `observeCancellation()`; USB uses the latched `WriteSync` stop source and per-row tokens.
- USB execution stays asynchronous, not a synchronous batch; cancellation may return before workers finish: keep shared ownership, draining and fixed active rows; no dangling captures.
- Restore descriptors, mounts, buffers, threads, signals, keybindings and terminal attributes on all relevant exit paths.
- Editor hooks/bindings stay on the UI thread; empty submission differs from EOF; preserve UTF-8, completion and history.
- Keep nested `SyncOutput`, frames built before the scope, row overwrite before clearing stale tails, fallbacks and efficient redraws. Never wait for input inside a synchronized frame.

### Safeguards

Preserve all safeguards below. Any changes must maintain their security guarantees and update relevant regression tests and Doxygen documentation.

- Never bypass destructive-operation identity, availability/mount, capacity, validation or confirmation checks. Revalidate USB identity and capacity (including raw sector padding) before destructive operations.
- Keep restrictive mount options and trusted executable lookup.
- Keep private conversion staging and atomic no-replace publication.
- Change ownership through file descriptors; same-filesystem renames keep ownership.
- Keep database path validation and privileged state-file checks.
- Escape untrusted terminal text before ANSI styling.
- Keep Windows image entry validation and decoder allocation limits.

### USB and conversion

- Preserve raw/Windows layouts, file routing, direct/buffered I/O, alignment, short-transfer recovery, exact logical sizes and flush-then-verify order.
- Use native libmount/libblkid and check returns. Signature wiping needs writable descriptors; a failed probe or wipe is not successful cleanup.
- CRC-64/ECMA-182: `writeCompleted` = write and final flush succeeded. With verification requested and supported, `completed` also needs a matching checksum. If the CPU cannot verify, skip readback, set `verificationUnavailable` and `completed` after a successful flush, and count the N/A row as written but unverified.
- Keep format parsing separate from shared `backend/converters/decoding/`; DAA/GBI and UIF stay independent of each other.
- Preserve output naming, size estimates, byte-exact extraction, malformed/truncated-input validation and incomplete-output cleanup.

## Build and test

Requires GCC 15+ (libstdc++ C++23 module), libmount, libblkid; Windows writing also needs partitioning/formatting tools.

- Build: `make`; variants `FAST=1`, `UNITY=0`, `STATIC=1` (needs static libraries).
- Tests: `make test-unit`, `make test-converters`, `make test-integration`; editor: `sh tests/nativeEditor/run.sh`.
- Sanitizers: `SANITIZE=1` ASan, `2` TSan, `3` UBSan; `bash bench/sanitizers.sh` runs all three over unit, converter and integration suites.
- Run as ordinary user; never run concurrent makes for one variant. `make test-privileged` (sudo) needs explicit authorization.
- Tests use temporary fixtures or disposable loop devices only, never physical devices, live mounts or real user data.

## Tests and benchmarks

- Add focused regression tests for changed behavior. After code changes, check affected callers and modes for unintended behavior changes.
- For performance-sensitive changes, compare affected workloads against the pre-change baseline when available. Investigate repeatable slowdowns even below the runner’s warning threshold.
- Before writing or changing tests, read "Adding tests" (including "Test-writing rules") in `tests/README.md`.
- Never weaken or disable tests, change compiler flags or alter production behavior just to pass. Do not commit generated output or `.std-cache/`.
- Performance-sensitive changes: run affected cases with `bash bench/run.sh --only NAME` (names: `--list`); `--baseline DIR` compares a separate checkout with matching build settings. Report unexpected skips, build errors and wrong results; timing warnings are advisory, so repeat surprising ones. Avoid storage-heavy workloads.
- Changing benchmarks, measured behavior, module names, exported APIs or build targets: read `bench/README.md`.

## Finish

Review the diff and run relevant tests (all unprivileged suites for shared infrastructure, if available). Update only affected docs, respecting protected files. Report changed files, behavior, validation actually run, skipped/failed tests and toolchain limits. Inspection, fixtures and sanitizers do not prove USB bootability or absence of regressions; claim nothing untested.
